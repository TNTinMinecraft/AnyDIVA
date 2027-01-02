#include "menu/cast_editor.h"

#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <cstddef>
#include <exception>
#include <map>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include "actors/assets.h"
#include "actors/costume.h"
#include "actors/shirt.h"
#include "pipeline/render.h"
#include "resources/rom.h"
#include "sprites/sprites.h"

namespace anydiva {
namespace {
// 保留中间的占位符，去掉末尾默认项。全员使用原曲阵容时返回空串。
std::string EncodeSelection(const std::vector<std::string>& edits) {
  auto last = std::find_if(edits.rbegin(), edits.rend(), [](const auto& e) {
                return e != "-";
              }).base();
  std::string value;
  for (auto it = edits.begin(); it != last; ++it) {
    if (!value.empty())
      value += ',';
    value += *it;
  }
  return value;
}

// 选曲卡片、编辑器和实际载入共用同一套回退规则。仅保存临时副本，重新挂载后可恢复原造型。
struct SavedLineup {
  std::vector<int> slots;
  std::vector<std::string> edits;
  std::map<int, std::string> preview;
  std::string missing;

  // 旧存档可能引用当前未挂载的 DLC 发型。优先保留可用的服装、印花和其余独立装备。
  // 恢复仅修改本次会话的副本，不覆盖用户的原始偏好。
  void Recover(const Song& song, const Wardrobe& outfits, size_t index,
               const std::string& saved) {
    auto& entry = edits[index];
    entry = OutfitBase(saved);
    if (entry.empty()) {
      // 空串会在序列化时吞掉首位逗号，必须为损坏的槽保留显式占位符。
      entry = "-";
      return;
    }
    try {
      ResolveCast(song, outfits, EncodeSelection(edits));
    } catch (const std::invalid_argument&) {
      entry = "-";
      return;
    }
    for (auto start = saved.find('+'); start != saved.npos;) {
      auto end = saved.find('+', start + 1);
      auto before = entry.size();
      entry.append(saved, start, end - start);
      try {
        ResolveCast(song, outfits, EncodeSelection(edits));
      } catch (const std::invalid_argument&) {
        entry.resize(before);
      }
      start = end;
    }
  }

  // 按实际槽号读取有动作的角色，只有遇到失效的保存项时才逐个验证。
  SavedLineup(const Song& song, const Wardrobe& outfits,
              const std::string& saved) {
    std::istringstream current(saved);
    for (auto& [id, code] : song.cast) {
      if (id < 0 || id > 5 || !song.parts.contains(id))
        continue;
      slots.push_back(id);
      std::string value;
      if (!std::getline(current, value, ',') || value.empty())
        value = "-";
      edits.push_back(std::move(value));
    }
    try {
      preview = ResolveCast(song, outfits, EncodeSelection(edits));
    } catch (const std::invalid_argument&) {
      auto original = edits;
      std::fill(edits.begin(), edits.end(), "-");
      for (size_t i = 0; i < original.size(); ++i)
        if (original[i] != "-") {
          edits[i] = original[i];
          try {
            ResolveCast(song, outfits, EncodeSelection(edits));
          } catch (const std::invalid_argument&) {
            Recover(song, outfits, i, original[i]);
            missing += "P" + std::to_string(slots[i] + 1) + " ";
          }
        }
      preview = ResolveCast(song, outfits, EncodeSelection(edits));
    }
  }
};
}  // namespace

// 单一解码线程只追踪最多六个演出位置和十张可见卡片，快速滚动不会积累任务。
struct CastEditor::CastPortraits {
  struct Image {
    int module = -1;
    SceneImage pixels;
  };

  using Picture = std::shared_ptr<const Image>;

  struct Entry {
    std::uint64_t used;
    Picture image;
  };

  const Rom& rom;
  std::mutex mutex;
  std::condition_variable_any wake;
  std::uint64_t generation{};
  std::vector<std::string> visible;
  std::unordered_map<std::string, Entry> cache;
  Wardrobe catalog;
  std::jthread worker;  // 最后声明，析构时先停线程，再释放锁、缓存与可见列表。

  // 预热只借用曲库中的歌曲引用，替换串按值交给线程，避免读取变化中的菜单状态。
  explicit CastPortraits(const Rom& r, const Song* warm = nullptr,
                         std::string initial = {})
      : rom(r),
        worker([this, warm, initial = std::move(initial)](
                   std::stop_token stop) { Run(stop, warm, initial); }) {}

  // 只能把已完成的目录交给 UI。预热未完成时返回空目录，由打开流程自行加载。
  Wardrobe TakeCatalog() {
    std::lock_guard lock(mutex);
    return std::move(catalog);
  }

  // 用当前页替换旧请求。空列表表示取消，首次取消也要使随后到达的预热结果失效。
  bool Request(std::vector<std::string> keys) {
    std::lock_guard lock(mutex);
    if (generation && keys == visible)
      return false;
    visible = std::move(keys);
    ++generation;
    for (auto& key : visible)
      if (auto hit = cache.find(key); hit != cache.end())
        hit->second.used = generation;
    wake.notify_one();
    return true;
  }

  // 用只读共享引用延长像素寿命，UI 解锁后上传时缓存可以同时淘汰旧项。
  Picture Find(const std::string& key) {
    std::lock_guard lock(mutex);
    auto it = cache.find(key);
    return it == cache.end() ? nullptr : it->second.image;
  }

  // 缺失图像也属于已处理项，防止自动截图一直等候不存在的资源。
  bool Ready(size_t* decoded) {
    std::lock_guard lock(mutex);
    size_t found = 0, count = 0;
    for (auto& key : visible)
      if (auto hit = cache.find(key); hit != cache.end()) {
        ++found;
        if (!hit->second.image->pixels.rgba.empty())
          ++count;
      }
    if (decoded)
      *decoded = count;
    return found == visible.size();
  }

  // 工作线程只处理 ROM 查找与 CPU 解码。读取前后核对可见性，跨页结果按造型键复用。
  void Run(std::stop_token stop, const Song* warm, const std::string& initial) {
    // 预热结束时可能已经打开了另一页，此时只移交目录，保留用户的新请求。
    if (warm)
      try {
        auto list = LoadWardrobe(rom);
        std::vector<std::string> first;
        for (auto& [key, label] : list) {
          if (first.empty() || first.back().compare(0, 3, key, 0, 3) != 0)
            first.push_back(key);
          if (first.size() == 10)
            break;
        }
        if (!warm->MusicOnly())
          try {
            for (auto& [id, key] : ResolveCast(*warm, list, initial)) {
              auto base = OutfitBase(key);
              if (std::find(first.begin(), first.end(), base) == first.end())
                first.push_back(std::move(base));
            }
          } catch (const std::invalid_argument&) {
          }  // 失效的保存项交给打开草稿时逐位置修复。
        std::lock_guard lock(mutex);
        catalog = std::move(list);
        if (!generation) {
          visible = std::move(first);
          ++generation;
        }
      } catch (const std::exception&) {
      }
    std::unordered_map<std::string, int> modules;
    std::unordered_map<int, std::weak_ptr<const Image>> aliases;
    while (!stop.stop_requested()) {
      std::string key;
      {
        std::unique_lock lock(mutex);
        if (!wake.wait(lock, stop, [&] {
              for (auto& k : visible)
                if (!cache.contains(k)) {
                  key = k;
                  return true;
                }
              return false;
            }))
          return;
      }
      auto wanted = [&] {
        std::lock_guard lock(mutex);
        return !stop.stop_requested() &&
               std::find(visible.begin(), visible.end(), key) != visible.end();
      };
      Picture result;
      try {
        auto [it, fresh] = modules.try_emplace(key, -1);
        if (fresh)
          it->second = CostumeModule(rom, key);
        int id = it->second;
        if (id >= 0 && !(result = aliases[id].lock())) {
          if (!wanted())
            continue;
          auto atlas =
              sprites::Load(rom.root, "sel_md" + sprites::PvCode(id) + "cmn");
          if (!wanted())
            continue;
          if (auto tile = atlas.find("md_img"); tile != atlas.end()) {
            auto& src = tile->second;
            if (src.width > 0 && src.height > 0 && src.width <= 1024 &&
                src.height <= 1024) {
              result = std::make_shared<Image>(Image{id, src.Decode()});
              aliases[id] = result;
            }
          }
        }
      } catch (const std::exception&) {
      }
      // 记录已确认的缺图，避免 UI 每帧重复发起同一失败请求。
      if (!result)
        result = std::make_shared<Image>();
      std::lock_guard lock(mutex);
      if (std::find(visible.begin(), visible.end(), key) == visible.end())
        continue;
      cache.emplace(key, Entry{generation, std::move(result)});
      if (cache.size() > 32)
        cache.erase(std::min_element(
            cache.begin(), cache.end(),
            [](auto& a, auto& b) { return a.second.used < b.second.used; }));
    }
  }
};

// 草稿持有本次演出的歌曲副本。曲库光标或正在替换的场景均可独立变化。
struct CastEditor::Draft {
  using Look = Wardrobe::value_type;

  struct ItemTab {
    CostumeSlot slot;
    const char* name;
  };

  static constexpr ItemTab kItemTabs[] = {{CostumeSlot::kHair, "发型"},
                                          {CostumeSlot::kHead, "头饰"},
                                          {CostumeSlot::kFace, "面饰"},
                                          {CostumeSlot::kNeck, "颈饰"},
                                          {CostumeSlot::kBack, "背饰"}};

  struct Portrait {
    Texture texture;
    float aspect = 1;
    int used{};
  };

  CastPortraits& images;
  const Wardrobe& outfits;
  Song source;
  std::vector<int> slots;
  std::vector<std::string> edits;
  std::map<int, std::string> preview;
  std::map<std::string, std::vector<const Look*>> by_code;
  std::map<std::string, std::string> shirt_bases;
  std::vector<const Look*> characters;
  std::unordered_map<int, Portrait> portraits;
  int uploads{};
  bool waiting{};
  int slot{}, cursor{}, page_offset{}, frame{};
  int page_cursor = -1;
  float wheel{};
  bool clothes{}, apply{}, close_pages{}, scroll_page{};
  bool equipment{}, scroll_item{};
  int item_tab{}, item_cursor{};
  std::vector<CostumeOption> options;
  std::string warning;

  // 按有动作数据的实际槽位建立草稿，保留原槽号以匹配多人演出的快捷键。
  Draft(CastPortraits& cache, const Wardrobe& list, const Song& song,
        const std::string& initial, bool clothing)
      : images(cache), outfits(list), source(song), clothes(clothing) {
    for (auto& entry : outfits) {
      auto& looks = by_code[entry.first.substr(0, 3)];
      if (entry.first.ends_with(":00"))
        shirt_bases[entry.first.substr(0, 3)] = entry.first;
      if (looks.empty())
        characters.push_back(&entry);
      looks.push_back(&entry);
    }
    SavedLineup lineup(source, outfits, initial);
    slots = std::move(lineup.slots);
    edits = std::move(lineup.edits);
    preview = std::move(lineup.preview);
    if (slots.empty() || characters.empty())
      throw std::runtime_error("该曲没有可替换的演出位置");
    if (!lineup.missing.empty())
      warning = lineup.missing + "已跳过当前缺少的造型或部件";
    Locate();
    RequestPortraits();
  }

  // 界面中的角色名称与曲库筛选代号共用顺序，跳过首项“全部角色”。
  static const char* Name(const std::string& key) {
    constexpr const char* names[]{
        "初音未来", "镜音铃",   "镜音连", "巡音流歌", "MEIKO",
        "KAITO",    "亚北音留", "弱音白", "咲音美可", "重音 Teto"};
    static_assert(std::size(names) + 1 == std::size(kCastFilters));
    for (size_t n = 0; n < std::size(names); ++n)
      if (key.starts_with(kCastFilters[n + 1]))
        return names[n];
    return "未知角色";
  }

  // 草稿只在预览或应用时交给外部，移动光标不改变已选造型。
  std::string Selection() const { return EncodeSelection(edits); }

  // 使用实际演出槽号查找解析后的造型，兼容不连续的演出位置。
  const std::string& Current() const { return preview.at(slots[slot]); }

  // 服装列表跟随当前角色，角色页则每人只显示一张代表卡片。
  const auto& CurrentOptions() const {
    return clothes ? by_code.at(Current().substr(0, 3)) : characters;
  }

  // 导航范围取决于当前页签，不能使用整份服装目录长度。
  int Count() const { return int(CurrentOptions().size()); }

  // 卡片布局固定为两行五列，末页不足十项仍可选。
  int Pages() const { return (Count() + 9) / 10; }

  // 角色页只比较代号，服装页还要区分模块及印花。
  bool Selected(const Look& look) const {
    return clothes ? OutfitBase(Current()) == look.first
                   : Current().compare(0, 3, look.first, 0, 3) == 0;
  }

  // 每次切换角色或装备分类才重建列表，使用共享衣橱快照，滚动时不访问磁盘。
  void LocateItem() {
    const auto part = kItemTabs[item_tab].slot;
    options = CostumeOptions(outfits, Current(), part);
    if (part != CostumeSlot::kHair)
      options.insert(options.begin(), CostumeOption{-2, "卸下", -1});
    options.insert(options.begin(), CostumeOption{-1, "服装默认", -1});
    int active = CostumeSelection(Current(), part);
    auto it = std::find_if(options.begin(), options.end(),
                           [active](const auto& o) { return o.id == active; });
    item_cursor = it == options.end() ? 0 : int(it - options.begin());
    scroll_item = true;
  }

  // 切换位置或页签时把光标对准实际穿着的造型，并清掉上页残留的滚轮位移。
  void Locate() {
    const auto& rows = CurrentOptions();
    auto it = std::find_if(rows.begin(), rows.end(),
                           [&](auto* entry) { return Selected(*entry); });
    cursor = it == rows.end() ? 0 : int(it - rows.begin());
    page_offset = cursor % 10;
    wheel = 0;
    if (equipment)
      LocateItem();
  }

  // 通过统一的造型解析器更新预览，确保联动演出位置与实际场景一致。
  void Update() {
    preview = ResolveCast(source, outfits, Selection());
    Locate();
  }

  // 标准造型按各演出位的原角色保存明确的替换串。推荐造型保留空串，
  // 下次装载时仍由当前 PV 的服装表和伪演员继承关系决定实际造型。
  void SetLineup(bool standard) {
    try {
      const auto encoded = standard ? StandardCast(source) : std::string{};
      auto next = ResolveCast(source, outfits, encoded);
      std::vector<std::string> selection(slots.size(), "-");
      if (standard) {
        for (std::size_t i = 0; i < slots.size(); ++i)
          selection[i] = next.at(slots[i]);
      }
      edits = std::move(selection);
      preview = std::move(next);
      warning.clear();
      Locate();
    } catch (const std::exception& e) {
      // 缺失角色资源时保留先前手工选定的整个草稿。
      warning = e.what();
    }
  }

  // 再次选择同一角色时保留已选服装，只有明确换装才覆盖完整造型。
  void Choose(int index) {
    auto& look = *CurrentOptions()[index];
    cursor = index;
    page_offset = index % 10;
    if (!clothes && Selected(look))
      return;
    edits[slot] = ReplaceOutfitBase(Current(), look.first);
    warning.clear();
    Update();
  }

  // 独立设计槽不参与预设卡片分页。试穿直接沿用角色的原始 T 恤版型与其余饰品。
  void ChooseShirt(int design) {
    auto base = shirt_bases.find(Current().substr(0, 3));
    if (base == shirt_bases.end())
      return;
    auto key = ShirtKey(base->second, design);
    if (CostumeModule(outfits, key) < 0)
      return;
    edits[slot] = ReplaceOutfitBase(Current(), key);
    warning.clear();
    Update();
  }

  // 跨过不足十项的末页时暂时夹紧光标，翻回完整页恢复原来的列。
  void Page(int direction) {
    int n = Pages();
    int to = (cursor / 10 + n + direction % n) % n;
    cursor = std::min(Count() - 1, to * 10 + page_offset);
  }

  // 与整套服装共用草稿和伪角色继承。本页移动光标不会改装，只有确认后才交给试穿。
  void ChooseItem(int index) {
    auto key = SetCostumeOption(outfits, Current(), kItemTabs[item_tab].slot,
                                options.at(index).id);
    if (key == Current())
      return;
    edits[slot] = std::move(key);
    warning.clear();
    Update();
  }

  // 手柄十字键切分类并移动，肩键在已展开的列表内一次跳十项。
  void ItemKey(SDL_Keycode key) {
    if (key == SDLK_LEFT || key == SDLK_RIGHT) {
      constexpr int count = int(std::size(kItemTabs));
      item_tab = (item_tab + count + (key == SDLK_LEFT ? -1 : 1)) % count;
      LocateItem();
    } else if (key == SDLK_RETURN || key == SDLK_KP_ENTER ||
               key == SDLK_SPACE) {
      ChooseItem(item_cursor);
    } else {
      int step = key == SDLK_UP         ? -1
                 : key == SDLK_DOWN     ? 1
                 : key == SDLK_PAGEUP   ? -10
                 : key == SDLK_PAGEDOWN ? 10
                                        : 0;
      if (step) {
        item_cursor =
            std::clamp(item_cursor + step, 0, int(options.size()) - 1);
        scroll_item = true;
      }
    }
  }

  // 页码下拉框优先处理方向键与 Esc，确认应用后忽略同帧剩余按键。
  void Key(SDL_Keycode k, bool ctrl) {
    if (apply)
      return;
    if (page_cursor >= 0) {
      if (k == SDLK_ESCAPE)
        close_pages = true;
      else if (k == SDLK_RETURN || k == SDLK_KP_ENTER || k == SDLK_SPACE) {
        Page(page_cursor - cursor / 10);
        close_pages = true;
      } else {
        int step = k == SDLK_UP         ? -1
                   : k == SDLK_DOWN     ? 1
                   : k == SDLK_PAGEUP   ? -8
                   : k == SDLK_PAGEDOWN ? 8
                                        : 0;
        page_cursor = std::clamp(page_cursor + step, 0, Pages() - 1);
        scroll_page = true;
      }
      return;
    }
    wheel = 0;
    if (k == SDLK_F3 || (ctrl && (k == SDLK_RETURN || k == SDLK_KP_ENTER)))
      apply = true;
    else if (k == SDLK_F4) {
      clothes = equipment || !clothes;
      equipment = false;
      Locate();
    } else if (k == SDLK_H || (!equipment && !clothes &&
                               (k == SDLK_PAGEUP || k == SDLK_PAGEDOWN))) {
      equipment = !equipment;
      Locate();
    } else if (k == SDLK_T) {
      ChooseShirt((ShirtSlot(Current()) + 1) % kShirtSlots);
    } else if (k == SDLK_TAB) {
      slot = (slot + 1) % int(slots.size());
      Locate();
    } else if (k >= SDLK_1 && k <= SDLK_6) {
      auto it = std::find(slots.begin(), slots.end(), int(k - SDLK_1));
      if (it != slots.end()) {
        slot = int(it - slots.begin());
        Locate();
      }
    } else if (k == SDLK_HOME)
      Locate();
    else if (k == SDLK_S || k == SDLK_P || k == SDLK_DELETE)
      SetLineup(k == SDLK_S);
    else if (k == SDLK_BACKSPACE) {
      edits[slot] = "-";
      Update();
    } else if (equipment)
      ItemKey(k);
    else if (k == SDLK_PAGEUP || k == SDLK_PAGEDOWN)
      Page(k == SDLK_PAGEUP ? -1 : 1);
    else if (k == SDLK_RETURN || k == SDLK_KP_ENTER || k == SDLK_SPACE)
      Choose(cursor);
    else {
      int delta = k == SDLK_LEFT    ? -1
                  : k == SDLK_RIGHT ? 1
                  : k == SDLK_UP    ? -5
                  : k == SDLK_DOWN  ? 5
                                    : 0;
      if (!delta)
        return;
      int n = Count();
      cursor = (cursor + n + delta % n) % n;
      page_offset = cursor % 10;
    }
  }

  // 先请求当前角色和各演出位置，再补齐可见卡片。相同造型在本页只解码一次。
  void RequestPortraits() {
    std::vector<std::string> keys;
    keys.reserve(16);
    auto add = [&](const std::string& key) {
      auto value = OutfitBase(key);
      if (std::find(keys.begin(), keys.end(), value) == keys.end())
        keys.push_back(std::move(value));
    };
    add(Current());
    for (int id : slots)
      add(preview.at(id));
    if (!equipment) {
      auto& rows = CurrentOptions();
      int first = cursor / 10 * 10;
      for (int n = first; n < std::min(first + 10, int(rows.size())); ++n)
        add(rows[n]->first);
    }
    if (images.Request(std::move(keys)) && ImGui::GetCurrentContext() &&
        ImGui::GetIO().BackendRendererName)
      waiting = true;
  }

  // 关闭时撤回尚未交给 UI 的请求，已有缓存供下次打开使用。
  void CancelPortraits() { images.Request({}); }

  // 只在 UI 线程创建 bgfx 纹理。每帧限制新上传数量，避免集中生成多级纹理造成停顿。
  void Picture(const std::string& key, ImVec2 origin, float w, float h) {
    if (w < 1 || h < 1 || !ImGui::GetIO().BackendRendererName)
      return;
    auto image = images.Find(OutfitBase(key));
    if (!image) {
      waiting = true;
      return;
    }
    if (image->module < 0)
      return;
    if (uploads >= 3 && !portraits.contains(image->module)) {
      waiting = true;
      return;
    }
    auto [it, fresh] = portraits.try_emplace(image->module);
    auto& p = it->second;
    p.used = frame;
    if (fresh) {
      ++uploads;
      try {
        p.aspect = float(image->pixels.width) / image->pixels.height;
        p.texture.UploadMaterial(image->pixels);
      } catch (const std::exception&) {
        return;
      }
    }
    if (!p.texture)
      return;
    float width = std::min(w, h * p.aspect), height = width / p.aspect;
    ImVec2 pos{origin.x + (w - width) / 2, origin.y + (h - height) / 2};
    ImGui::GetWindowDrawList()->AddImage(p.texture.Id(), pos,
                                         {pos.x + width, pos.y + height});
  }

  // 侧栏保留原始演出编号，小窗口优先显示位置列表，空间足够再显示放大图。
  void DrawSlots() {
    ImGui::SeparatorText("演出位置");
    float line = ImGui::GetTextLineHeight();
    auto area = ImGui::GetContentRegionAvail();
    const float minimum = 2 * line + 2;
    float row = std::clamp((area.y - line - 12) / slots.size() - 5, minimum,
                           std::max(minimum, 74.f));
    for (int n = 0; n < int(slots.size()); ++n) {
      auto& look = preview.at(slots[n]);
      ImGui::PushID(n);
      auto p = ImGui::GetCursorScreenPos();
      if (ImGui::Selectable("##slot", slot == n, 0, {area.x, row})) {
        slot = n;
        Locate();
      }
      Picture(look, p, row, row);
      auto* draw = ImGui::GetWindowDrawList();
      float y = p.y + (row - 2 * line) / 2;
      auto text = "P" + std::to_string(slots[n] + 1) + "  " + Name(look);
      draw->AddText({p.x + row + 4, y}, ImGui::GetColorU32(ImGuiCol_Text),
                    text.c_str());
      auto detail = OutfitBase(look);
      if (detail != look)
        detail += "  自定义";
      draw->AddText({p.x + row + 4, y + line},
                    ImGui::GetColorU32(ImGuiCol_TextDisabled),
                    Fit(detail.c_str(), area.x - row - 5).c_str());
      ImGui::SetItemTooltip("%s", look.c_str());
      ImGui::PopID();
    }
    auto& look = Current();
    if (ImGui::GetContentRegionAvail().y > 4 * line) {
      ImGui::SeparatorText(look.find('+') == look.npos ? "当前造型"
                                                       : "服装原图");
      float height = ImGui::GetContentRegionAvail().y -
                     2 * ImGui::GetTextLineHeightWithSpacing();
      if (height > 0) {
        Picture(look, ImGui::GetCursorScreenPos(), area.x, height);
        ImGui::Dummy({area.x, height});
      }
      auto base = OutfitBase(look);
      if (int design = ShirtSlot(look); design >= 0) {
        ImGui::Text("自定义 T 恤 %c", 'A' + design);
        return;
      }
      for (auto* e : by_code.at(look.substr(0, 3)))
        if (e->first == base) {
          ImGui::TextUnformatted(Fit(e->second.c_str(), area.x).c_str());
          ImGui::SetItemTooltip("%s", e->second.c_str());
          break;
        }
    }
  }

  // 让字体测量函数选取有效的 UTF-8 截断点，避免裁断日文服装名。
  static std::string Fit(const char* text, float width) {
    if (ImGui::CalcTextSize(text).x <= width)
      return text;
    float room = std::max(0.f, width - ImGui::CalcTextSize("…").x);
    const char* end = text;
    ImGui::GetFont()->CalcTextSizeA(ImGui::GetFontSize(), room, 0, text,
                                    nullptr, &end);
    return std::string(text, end) + "…";
  }

  // 累加触控板的小数位移和单帧多个滚轮刻度，页码下拉框打开时独占滚动。
  void DrawPages() {
    if (page_cursor < 0 && ImGui::IsWindowHovered()) {
      wheel = std::clamp(wheel - ImGui::GetIO().MouseWheel, -1024.f, 1024.f);
      int steps = int(wheel);
      if (steps) {
        Page(steps);
        wheel -= steps;
      }
    } else
      wheel = 0;
    ImGui::BeginDisabled(Pages() == 1);
    if (ImGui::Button("上一页"))
      Page(-1);
    ImGui::SameLine();
    auto text = "第 " + std::to_string(cursor / 10 + 1) + " / " +
                std::to_string(Pages()) + " 页";
    ImGui::SetNextItemWidth(154);
    if (ImGui::BeginCombo("##wardrobePage", text.c_str(),
                          ImGuiComboFlags_HeightLarge)) {
      if (page_cursor < 0) {
        page_cursor = cursor / 10;
        scroll_page = true;
      }
      for (int i = 0; i < Pages(); ++i) {
        auto title = "第 " + std::to_string(i + 1) + " 页    " +
                     std::to_string(i * 10 + 1) + "–" +
                     std::to_string(std::min(Count(), i * 10 + 10));
        if (ImGui::Selectable(title.c_str(), i == page_cursor,
                              ImGuiSelectableFlags_NoAutoClosePopups)) {
          Page(i - cursor / 10);
          close_pages = true;
        }
        if (i == page_cursor && scroll_page)
          ImGui::SetScrollHereY();
      }
      scroll_page = false;
      if (close_pages) {
        ImGui::CloseCurrentPopup();
        page_cursor = -1;
        close_pages = false;
      }
      ImGui::EndCombo();
    } else {
      page_cursor = -1;
      close_pages = false;
    }
    ImGui::SameLine();
    if (ImGui::Button("下一页"))
      Page(1);
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button("定位已选"))
      Locate();
    ImGui::SetItemTooltip("Home 返回已选造型所在的页");
  }

  // 滚动时只提交可见行，保留当前佩戴标记和独立的键盘焦点。
  // 服装缩略图不含替换件，实际效果由 Live 的 F7 入口展示。
  void DrawEquipment() {
    float width = ImGui::GetContentRegionAvail().x;
    float step = std::floor((width - 4 * ImGui::GetStyle().ItemSpacing.x) / 5);
    if (shirt_bases.contains(Current().substr(0, 3))) {
      for (int i = 0; i < kShirtSlots; ++i) {
        if (i)
          ImGui::SameLine();
        bool active = ShirtSlot(Current()) == i;
        if (active)
          ImGui::PushStyleColor(
              ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
        auto title = std::string("T 恤 ") + char('A' + i);
        if (ImGui::Button(title.c_str(), {step, 0}))
          ChooseShirt(i);
        ImGui::SetItemTooltip("T 循环选择设计。保存图案请进自定义菜单。");
        if (active)
          ImGui::PopStyleColor();
      }
    }
    for (int i = 0; i < int(std::size(kItemTabs)); ++i) {
      if (i)
        ImGui::SameLine();
      bool active = i == item_tab;
      if (active)
        ImGui::PushStyleColor(ImGuiCol_Button,
                              ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
      if (ImGui::Button(kItemTabs[i].name, {step, 0}) && !active) {
        item_tab = i;
        LocateItem();
      }
      if (active)
        ImGui::PopStyleColor();
    }
    ImGui::TextDisabled("← → 部位    ↑ ↓ 选择    Enter 装备    Home 定位已选");
    int selected = CostumeSelection(Current(), kItemTabs[item_tab].slot);
    int picked = -1;
    if (ImGui::BeginChild("##equipment", {0, 0}, ImGuiChildFlags_Borders)) {
      ImGuiListClipper clip;
      clip.Begin(int(options.size()));
      if (scroll_item)
        clip.IncludeItemByIndex(item_cursor);
      while (clip.Step()) {
        for (int i = clip.DisplayStart; i < clip.DisplayEnd; ++i) {
          const auto& item = options[i];
          ImGui::PushID(i);
          bool active = item.id == selected;
          if (active)
            ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(81, 226, 210, 255));
          auto label =
              std::string(active ? "已选    " : "            ") + item.name;
          if (ImGui::Selectable(label.c_str(), item_cursor == i))
            picked = i;
          if (item.id >= 0)
            ImGui::SetItemTooltip("%s    ID %d", item.name.c_str(), item.id);
          if (scroll_item && i == item_cursor)
            ImGui::SetScrollHereY(.5f);
          if (active)
            ImGui::PopStyleColor();
          ImGui::PopID();
        }
      }
      scroll_item = false;
    }
    ImGui::EndChild();
    if (picked >= 0)
      ChooseItem(picked);
  }

  // 按当前页的有效区间绘制十格，光标高亮和已选造型边框分别表达焦点与草稿状态。
  void DrawChoices() {
    auto tab = [&](const char* label, bool clothing, bool items = false) {
      bool active = equipment == items && (items || clothes == clothing);
      if (active)
        ImGui::PushStyleColor(ImGuiCol_Button,
                              ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
      if (ImGui::Button(label, {items ? 134.f : 96.f, 0}) && !active) {
        if (!items)
          clothes = clothing;
        equipment = items;
        Locate();
      }
      if (active)
        ImGui::PopStyleColor();
    };
    tab("角色", false);
    ImGui::SameLine();
    tab("服装", true);
    ImGui::SameLine();
    tab("发型与饰品 H", false, true);
    ImGui::SameLine();
    if (equipment) {
      ImGui::Text("P%d   %s", slots[slot] + 1, Name(Current()));
      DrawEquipment();
      return;
    }
    if (clothes)
      ImGui::Text("P%d   %s   %d 套", slots[slot] + 1, Name(Current()),
                  Count());
    else
      ImGui::Text("P%d   %d 位角色", slots[slot] + 1, Count());
    if (clothes) {
      // 只列当前角色的缺件。禁用项不占分页，也不会覆盖用户上次保存的造型。
      const auto code = Current().substr(0, 3);
      const auto& missing = outfits.Unavailable();
      const auto count = std::count_if(
          missing.begin(), missing.end(),
          [&](const auto& row) { return row.first.starts_with(code); });
      if (count) {
        ImGui::SameLine();
        ImGui::TextDisabled("缺件 %d", int(count));
        if (ImGui::IsItemHovered()) {
          ImGui::BeginTooltip();
          ImGui::TextUnformatted("以下造型缺少衣身模型，暂不可选");
          for (const auto& [key, file] : missing)
            if (key.starts_with(code))
              ImGui::Text("%s   %s", key.c_str(), file.c_str());
          ImGui::EndTooltip();
        }
      }
      DrawPages();
    } else
      ImGui::TextDisabled(
          "Enter / A 选人    F4 / X 换装    H / LB、RB 发型与饰品");
    ImGui::Separator();
    auto area = ImGui::GetContentRegionAvail();
    auto gap = ImGui::GetStyle().ItemSpacing;
    float w = std::floor((area.x - 4 * gap.x) / 5);
    float h = std::floor((area.y - gap.y) / 2) - 1;
    float line = ImGui::GetTextLineHeight();
    int first = cursor / 10 * 10, stop = std::min(Count(), first + 10);
    for (int i = first; i < stop; ++i) {
      if (i % 5)
        ImGui::SameLine();
      auto& e = *CurrentOptions()[i];
      auto p = ImGui::GetCursorScreenPos();
      ImGui::PushID(i);
      if (ImGui::Selectable("##choice", cursor == i, 0, {w, h}))
        Choose(i);
      if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s   %s\n%s", Name(e.first), e.first.c_str(),
                          e.second.c_str());
      bool chosen = Selected(e);
      auto* draw = ImGui::GetWindowDrawList();
      ImU32 accent = IM_COL32(81, 226, 210, 255);
      if (chosen)
        draw->AddRect(p, {p.x + w, p.y + h}, accent, 3, 0, 2);
      Picture(e.first, {p.x + 4, p.y + 4}, w - 8, h - 2 * line - 12);
      if (chosen) {
        auto size = ImGui::CalcTextSize("已选");
        draw->AddRectFilled({p.x + 2, p.y + 2},
                            {p.x + size.x + 10, p.y + line + 5},
                            IM_COL32(7, 45, 48, 225), 3);
        draw->AddText({p.x + 6, p.y + 3}, accent, "已选");
      }
      auto caption = [&](const char* s, float y, ImU32 color) {
        float x = p.x + std::max(4.f, (w - ImGui::CalcTextSize(s).x) / 2);
        draw->PushClipRect({p.x + 3, p.y}, {p.x + w - 3, p.y + h}, true);
        draw->AddText({x, y}, color, s);
        draw->PopClipRect();
      };
      auto title = Fit(clothes ? e.second.c_str() : Name(e.first), w - 8);
      caption(title.c_str(), p.y + h - 2 * line - 6,
              ImGui::GetColorU32(ImGuiCol_Text));
      auto detail =
          clothes
              ? e.first
              : e.first.substr(0, 3) + "   " +
                    std::to_string(by_code.at(e.first.substr(0, 3)).size()) +
                    " 套";
      caption(detail.c_str(), p.y + h - line - 4,
              chosen ? accent : ImGui::GetColorU32(ImGuiCol_TextDisabled));
      ImGui::PopID();
    }
  }

  // UI 帧内保留最近引用过的纹理。仅实机演出传入风格切换及舞台预览按钮。
  void Draw(bool& cancel, LiveCastTools* tools = nullptr) {
    ++frame;
    uploads = 0;
    waiting = false;
    std::erase_if(portraits,
                  [&](auto& entry) { return entry.second.used + 2 < frame; });
    auto title = std::string(tools ? "Live    PV" : "PV") +
                 sprites::PvCode(source.id) + "    " + source.title;
    float width = ImGui::GetContentRegionAvail().x;
    if (tools)
      ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(
        Fit(title.c_str(), tools ? width - 270 : width).c_str());
    ImGui::SetItemTooltip("%s", title.c_str());
    if (tools) {
      ImGui::SameLine(ImGui::GetWindowWidth() - 260);
      if (ImGui::Button(tools->toon ? "MM  |  F2" : "FT  |  F2", {100, 0}))
        tools->toggle_style = true;
      ImGui::SameLine();
      if (ImGui::Button("舞台预览  F7", {-1, 0}))
        tools->preview = true;
      ImGui::SetItemTooltip("用当前镜头预览选中的阵容。确认应用后才保存。");
    }
    float footer = ImGui::GetFrameHeightWithSpacing() +
                   ImGui::GetTextLineHeightWithSpacing();
    float sidebar =
        std::clamp(ImGui::GetContentRegionAvail().x * .26f, 238.f, 310.f);
    if (ImGui::BeginChild("##positions", {sidebar, -footer},
                          ImGuiChildFlags_Borders))
      DrawSlots();
    ImGui::EndChild();
    ImGui::SameLine();
    if (ImGui::BeginChild(
            "##choices", {0, -footer}, ImGuiChildFlags_Borders,
            ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse))
      DrawChoices();
    ImGui::EndChild();
    // 手柄进入编辑器后与选曲页的按键含义不同。预览和风格仅在实际演出中可用。
    const char* pad =
        tools
            ? "手柄   A 选择   X 切换   Start 位置   LB/RB 翻页   L3 预览   R3 风格   Y 应用   B 取消"
            : "手柄   A 选择   X 切换   Start 位置   LB/RB 翻页   Y 应用   B 取消";
    ImGui::TextDisabled("%s", Fit(pad, width).c_str());
    ImGui::SetItemTooltip("%s", pad);
    if (ImGui::Button("角色标准造型"))
      SetLineup(true);
    ImGui::SetItemTooltip("S  全员换回原角色的标准服装，应用后保存");
    ImGui::SameLine();
    if (ImGui::Button("PV 推荐造型"))
      SetLineup(false);
    ImGui::SetItemTooltip("P / Delete  清除所有手工替换，恢复曲目推荐造型");
    ImGui::SameLine();
    if (ImGui::Button("位置默认", {100, 0}))
      Key(SDLK_BACKSPACE, false);
    ImGui::SetItemTooltip("Backspace 只恢复当前演出位置");
    ImGui::SameLine();
    const float actions = ImGui::GetWindowWidth() - 208;
    const char* note =
        warning.empty() ? "Tab 位置   F4 切换   H 饰品   Enter 选择   F3 应用"
                        : warning.c_str();
    float room = actions - ImGui::GetCursorPosX() - 8;
    const char* visible = warning.empty() && ImGui::CalcTextSize(note).x > room
                              ? "Tab 位置   F4 切换   Enter 选择   F3 应用"
                              : note;
    ImGui::TextDisabled("%s", Fit(visible, room).c_str());
    ImGui::SetItemTooltip("%s", note);
    ImGui::SameLine(actions);
    if (ImGui::Button("取消", {90, 0}))
      cancel = true;
    ImGui::SameLine();
    if (ImGui::Button("应用", {-1, 0}))
      apply = true;
    if (apply || cancel)
      CancelPortraits();
    else
      RequestPortraits();
  }
};

// 编辑器随曲库存在，后台解码线程推迟到预热或首次打开才创建。
CastEditor::CastEditor(const Rom& r, Wardrobe& list) : rom_(r), outfits_(list) {
}

// 两个私有类型均在此处完整定义，逆序析构使草稿先于其借用的缓存释放。
CastEditor::~CastEditor() = default;

// 在打开标题界面时只启动一次，不抢占已经开始的手动翻页请求。
void CastEditor::WarmUp(const Song& song, std::string initial) {
  if (!portraits_)
    portraits_ =
        std::make_unique<CastPortraits>(rom_, &song, std::move(initial));
}

// 不创建弹窗或后台任务，保证直接启动和连续播放也能处理缺少部分 DLC 的保存项。
std::string CastEditor::AvailableSelection(const Song& song,
                                           const Wardrobe& outfits,
                                           const std::string& saved) {
  return EncodeSelection(SavedLineup(song, outfits, saved).edits);
}

// 曲库与编辑器共用已加载的服装目录。构造新草稿成功后再替换旧草稿。
void CastEditor::Open(const Song& song, const std::string& initial,
                      bool clothes) {
  if (outfits_.empty() && portraits_)
    outfits_ = portraits_->TakeCatalog();
  if (outfits_.empty())
    outfits_ = LoadWardrobe(rom_);
  if (!portraits_)
    portraits_ = std::make_unique<CastPortraits>(rom_);
  draft_ =
      std::make_unique<Draft>(*portraits_, outfits_, song, initial, clothes);
}

// Esc 先关闭页码选择器，第二次才取消整个草稿。应用请求留给弹窗本帧消费。
bool CastEditor::Key(SDL_Keycode key, bool ctrl) {
  if (!draft_)
    return true;
  bool dismiss = key == SDLK_ESCAPE && draft_->page_cursor < 0;
  if (!dismiss)
    draft_->Key(key, ctrl);
  if (dismiss || draft_->apply)
    draft_->CancelPortraits();
  else
    draft_->RequestPortraits();
  return dismiss;
}

// 标题栏关闭或取消优先于提交。舞台预览让播放器暂时接管画面，草稿仍可返回。
std::optional<CastEditor::Change> CastEditor::Draw(bool open, bool& dismiss,
                                                   LiveCastTools* tools) {
  if (!draft_ || dismiss)
    return std::nullopt;
  if (!draft_->apply)
    draft_->Draw(dismiss, tools);
  if (!open || dismiss)
    return std::nullopt;
  if (draft_->apply)
    return Change{draft_->source.id, draft_->Selection(), false};
  if (tools && tools->preview && draft_->page_cursor < 0)
    return Change{draft_->source.id, draft_->Selection(), true};
  return std::nullopt;
}

// 关闭曲库时可能仍在后台预热，尚未创建草稿也需要撤回请求。
void CastEditor::CancelPortraits() {
  if (portraits_)
    portraits_->Request({});
}

// 截图必须同时等到后台已处理本页和 UI 已上传最后一批纹理。
bool CastEditor::PortraitsReady(std::size_t* decoded) const {
  if (decoded)
    *decoded = 0;
  return !draft_ || (portraits_->Ready(decoded) && !draft_->waiting);
}

}  // namespace anydiva
