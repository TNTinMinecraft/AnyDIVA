#include <algorithm>
#include <array>
#include <cmath>
#include <exception>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

#include "actors/shirt.h"
#include "menu/library.h"
#include "menu/rom_menu_state.h"
#include "sprites/sprites.h"

namespace anydiva {
namespace {
using rom_menu_internal::AnimationBook;
using rom_menu_internal::kLabelInk;
using rom_menu_internal::LayerSuffix;
using rom_menu_internal::LayoutAnchor;

// 入口没有标记时使用真实长度。常驻动画与入场分属两层，不能让入场动画周期性重播。
std::pair<std::string, float> LayoutFrame(AnimationBook& book,
                                          const std::string& name, float age) {
  const auto first = name + "_in";
  if (age < book.Length(first))
    return {first, age};
  const auto loop = name + "_loop";
  return {loop, std::fmod(std::max(0.f, age - book.Length(first)),
                          std::max(1.f, book.Length(loop)))};
}
}  // namespace

// 可见图块按与选曲页一致的键复用，离开列表两帧后交给菜单画布淘汰。缺图只跳过当前项。
const SceneImage* RomMenu::State::CustomImage(const std::string& stem,
                                              std::string_view tile) {
  if (auto image = canvas_.FindImage(stem, true))
    return image;
  if (custom_.missing_images.contains(stem))
    return nullptr;
  try {
    auto atlas = sprites::Load(library_.rom_.root, stem);
    if (auto it = atlas.find(std::string(tile)); it != atlas.end())
      return canvas_.Image(stem, it->second);
  } catch (const std::exception&) {
    // 损坏的缩略图不影响可用造型本身，下一次打开自定义将重试。
  }
  custom_.missing_images.insert(stem);
  return nullptr;
}

// 某些造型共享一个缩略图。按模块号查找，独立饰品不能改变原服装图集的名字。
const SceneImage* RomMenu::State::ModuleImage(const std::string& look) {
  const int id = CostumeModule(library_.outfits_, look);
  if (id < 0)
    return nullptr;
  return CustomImage("sel_md" + sprites::PvCode(id) + "cmn", "md_img");
}

// 原版角色牌独立播放入场和循环，数字与主副衣装挂在同一帧的局部锚点上。
// 仅有一套衣装的演出位没有第二行文字。
void RomMenu::State::DrawCustomRole(AnimationBook& book, MenuOverlay& ui,
                                    const CustomRole& role, LayoutAnchor origin,
                                    float age) {
  const char* layer = role.guest ? "chara_guest_01" : "chara_vocal";
  const float frame = book.Loop(layer, age);
  book.Draw(layer, frame, origin);
  const auto slot = origin.Apply(book.Anchor(layer, "p_chara_num01_c", frame));
  const auto number = "chara_num_" + LayerSuffix(role.number);
  if (book.Length(number) > 0)
    book.Draw(number, 0, slot);
  else if (slot.alpha > 0)
    ui.Label(std::to_string(role.number), slot.x, slot.y, 30, 38);
  if (role.costume != CustomRole::Costume::kSingle) {
    const bool main = role.costume == CustomRole::Costume::kMain;
    book.Draw(main ? "chara_cos_main" : "chara_cos_sub", 0,
              origin.Apply(book.Anchor(layer, "p_chara_cos_c", frame)));
  }
}

// 中心位先加载。每帧只推进一个未就绪模型的上传，已就绪的侧位继续播放待机动作。
// 同造型、同机位复用本帧的纹理，不能把背面或试穿草稿借给其他位置。
std::array<ImTextureID, 6> RomMenu::State::RenderCustomModels(double time,
                                                              int turn) {
  std::array<ImTextureID, 6> images{};
  custom_models_ready_ = false;
  if (!renderer_ || library_.opts_.cpu_aet)
    return images;
  const auto& c = custom_;
  if (c.looks.size() > images.size() || size_t(c.part) >= c.looks.size())
    throw std::out_of_range("Invalid customization lineup");
  const bool preview = c.step == CustomStep::kPreview;
  const auto& active = preview ? c.preview : c.looks[c.part];
  // 共享造型切换中心位时先转交已有资源。不能在渲染侧位后再移动已借出的纹理。
  auto& center = custom_previews_[c.part];
  if (!preview && !center.Matches(active)) {
    for (auto& candidate : custom_previews_) {
      if (candidate.Matches(active)) {
        center.Swap(candidate);
        break;
      }
    }
  }
  images[c.part] = center.Draw(library_.rom_, active, library_.toon_, time,
                               turn, c.zoom, {}, c.part);
  custom_models_ready_ = images[c.part] != 0;
  if (preview)
    return images;

  bool loading = !custom_models_ready_ && !center.Failed();
  for (int i = 0; i < int(c.looks.size()); ++i) {
    if (i == c.part)
      continue;
    auto& model = custom_previews_[i];
    // 同款只交给一个位置加载。加载失败时也复用空结果，避免其他位置逐帧重试。
    int owner = !turn && !c.zoom && c.looks[i] == active ? c.part : i;
    for (int j = 0; j < i && owner == i; ++j) {
      if (j != c.part && c.looks[j] == c.looks[i])
        owner = j;
    }
    if (owner != i) {
      images[i] = images[owner];
      model.Clear();
      continue;
    }
    // 切换全曲预设后，旧模型已就绪不代表新造型可用。
    if (!loading || (model.Ready() && model.Matches(c.looks[i]))) {
      images[i] = model.Draw(library_.rom_, c.looks[i], library_.toon_, time, 0,
                             0, {}, i);
      if (!images[i] && !model.Failed())
        loading = true;
    } else if (!model.Matches(c.looks[i])) {
      model.Clear();
    }
    custom_models_ready_ &= images[i] != 0;
  }
  return images;
}

// 录屏 406、444 秒的中心角色脚部在页脚后面。模型未就绪或使用 CPU 合成时
// 暂用原始缩略图。返回点击的演出槽号，未命中为 −1。
int RomMenu::State::DrawCustomActor(AnimationBook& book, MenuOverlay& ui,
                                    double time) {
  auto& c = custom_;
  const bool preview = c.step == CustomStep::kPreview;
  const bool list = c.section != CustomSection::kShirt &&
                    (c.step == CustomStep::kList ||
                     (c.step == CustomStep::kConfirm && !c.items.empty()));
  const auto& look = preview ? c.preview : c.looks[c.part];
  // 原版 144217 第 10896 帧的背部道具列表会把角色转向背面。
  // 试穿中的手动相机角度保持独立，回到列表和退出列表都不累计旋转。
  const bool show_back =
      c.section == CustomSection::kItem && c.group == 3 && (list || preview);
  const int turn = (c.turn + (show_back ? 12 : 0)) % 24;
  const auto models = RenderCustomModels(time, turn);
  const auto texture = models.at(c.part);
  const float age =
      UseStaticLayout() ? 15.f : float((time - page_opened_) * 60);
  // chara_part_pos 只有中、左、右三个挂点。超过三人时从左右挂点向上排成
  // 紧凑双列，保留所有可点位置。
  const bool compact = c.looks.size() > 3;
  const int rows = int(c.looks.size()) / 2;
  constexpr float kActorClipBottom = 673.f;
  int clicked_slot = -1;
  int n = 0;
  if (list)
    canvas_.SetClip(0, int(kActorClipBottom * rom_menu_internal::kCanvasScale));
  for (size_t i = 0; i < c.looks.size() && !preview; ++i) {
    if (int(i) == c.part)
      continue;
    const int column = n % 2;
    const int row = n / 2;
    auto origin =
        book.Anchor("chara_part_pos",
                    column ? "p_chara_part_03_c" : "p_chara_part_02_c", 0);
    if (compact) {
      origin.y -= (rows - 1 - row) * 198.f;
      origin.sx *= .8f;
      origin.sy *= .8f;
    }
    // 444 秒侧位角色从头到脚约 600 设计像素，选装时下缘与中心角色一起被列表裁掉。
    const float h = compact ? 150.f : 720.f;
    LayoutAnchor image{origin.x, origin.y - (compact ? 55.f : 105.f),
                       h * 408 / 494, h};
    if (models[i]) {
      image.w = h * 2 / 3;
      canvas_.DrawPreview(models[i], image);
    } else {
      canvas_.DrawTile(ModuleImage(c.looks[i]), image);
    }
    DrawCustomRole(book, ui, c.roles[i], origin, age);
    // 缩略图左右透明留白不属于角色。点击位置还要避开列表盖住的下半身。
    if ((!list || ui.mouse_y < kActorClipBottom) &&
        (ui.Hit(origin) || ui.Hit(image, std::min(image.w, origin.w))))
      clicked_slot = c.slots[i];
    ++n;
  }
  const float height = preview ? 1020.f : 1120.f;
  const float center = preview ? 502.f : 690.f;
  if (texture)
    canvas_.DrawPreview(texture, {960, center, height * 2 / 3, height});
  else
    canvas_.DrawTile(ModuleImage(look),
                     {960, list ? 393.f : 561.f, list ? 438.f : 608.f,
                      list ? 530.f : 736.f});
  if (list)
    canvas_.SetClip(0, sprites::kScreenH);
  if (!preview)
    DrawCustomRole(book, ui, c.roles[c.part],
                   book.Anchor("chara_part_pos", "p_chara_part_01_c", 0), age);
  if (c.applied >= 0 && !UseStaticLayout()) {
    const char* fx = "eff_mdl_change_single";
    const float age = float((time - c.applied) * 60);
    if (age < book.Length(fx))
      book.Draw(fx, age);
    else
      c.applied = -1;
  }
  return clicked_slot;
}

// 主页六行、模型八组和配件四区使用各自的定位动画。焦点板比普通板宽，最后提交以保留发光边缘。
void RomMenu::State::DrawCustomRows(AnimationBook& book, MenuOverlay& ui,
                                    float elapsed) {
  static constexpr const char* kHome[] = {
      "menu_plate_mdl",    "menu_plate_hair",  "menu_plate_item",
      "menu_plate_tshirt", "menu_plate_sound", "menu_plate_setting"};
  static constexpr const char* kModels[] = {
      "mdl_plate_mik", "mdl_plate_rin", "mdl_plate_len",   "mdl_plate_luk",
      "mdl_plate_kai", "mdl_plate_mei", "mdl_plate_other", "mdl_plate_rand"};
  static constexpr const char* kItems[] = {"item_plate_head", "item_plate_face",
                                           "item_plate_neck",
                                           "item_plate_back"};
  auto& c = custom_;
  bool home = c.step == CustomStep::kHome;
  int count = home ? 6 : CustomGroups();
  if (count == 1)
    return;
  int selected = home ? int(c.section) : c.group;
  auto [layout, frame] = LayoutFrame(book,
                                     home         ? "top_menu_list"
                                     : count == 8 ? "mdl_chara_list"
                                                  : "item_region_list",
                                     elapsed);
  const std::string prefix = home         ? "p_top_menu_list"
                             : count == 8 ? "p_chara_list"
                                          : "p_item_list";
  const float age = UseStaticLayout() ? 60.f : float((Now() - c.moved) * 60);
  int hit = -1;
  for (int pass = 0; pass < count; ++pass) {
    const int row = pass == count - 1  ? selected
                    : pass >= selected ? pass + 1
                                       : pass;
    const bool active = row == selected;
    auto box = book.Anchor(layout, prefix + LayerSuffix(row + 1) + "_c", frame);
    if (home && row == int(CustomSection::kShirt) && !c.has_shirts)
      box.alpha *= .45f;
    std::string layer = home         ? kHome[row]
                        : count == 8 ? kModels[row]
                                     : kItems[row];
    // 按钮根层已带图像中心偏移，直接挂在对应的中心点，不再扣除半宽高。
    float sample = active ? book.Loop(layer, age, false)
                          : std::max(0.f, book.Marker(layer, "ed_in"));
    const size_t first = canvas_.Commands().size();
    book.Draw(layer, sample, box);
    // 445 秒的菱形槽位标注跟随已装备的角色。光标跨到另一组时，标记仍留在原组。
    if (!home && count == 8 && row != 7) {
      int group = CharacterGroup(c.looks[c.part]);
      const auto& role = c.roles[c.part];
      const auto mark =
          std::string(role.guest ? "mdl_icon_part_g" : "mdl_icon_part_v") +
          LayerSuffix(role.number);
      if (group == row && book.Length(mark) > 0)
        book.Draw(mark, 0,
                  box.Apply(book.Anchor(layer, "p_chara_list_part_c", sample)));
    }
    if (ui.clicked && canvas_.HitButton(first, ui.mouse_x, ui.mouse_y))
      hit = row;
  }
  if (hit >= 0) {
    ui.clicked = false;
    if (hit == selected)
      CustomKey(SDLK_RETURN);
    else
      CustomFocus(hit);
  }
}

// 原版 144217 的第 13497 帧使用 tshirt_top_menu_list 与独立的 A–E 按钮，
// 每个图块本身携带本地化字样，点击与键盘共用同一候选表。
void RomMenu::State::DrawShirtSlots(AnimationBook& book, MenuOverlay& ui,
                                    float elapsed, float age) {
  auto [layout, frame] = LayoutFrame(book, "tshirt_top_menu_list", elapsed);
  const int count = int(custom_.items.size());
  for (int i = 0; i < count; ++i) {
    auto p = book.Anchor(layout, "p_top_menu_list" + LayerSuffix(i + 1) + "_c",
                         frame);
    auto layer = std::string("menu_plate_tshirt_") +
                 char('a' + ShirtSlot(custom_.items[i].outfit));
    bool active = i == custom_.cursor;
    float sample =
        active ? book.Loop(layer, age, false) : book.Marker(layer, "ed_in");
    const auto first = canvas_.Commands().size();
    book.Draw(layer, sample, p);
    if (ui.clicked && canvas_.HitButton(first, ui.mouse_x, ui.mouse_y)) {
      ui.clicked = false;
      if (active)
        CustomKey(SDLK_RETURN);
      else
        CustomCursor(i, 0);
    }
  }
  book.Draw("tshirt_sub06_txt", std::min(elapsed, 14.f));
}

// 余额和报价共用 ROM 数字图集。按十进制位取锚点，0 保留个位，不绘制多余前导零。
void RomMenu::State::DrawCustomVp(AnimationBook& book, std::string_view layer,
                                  int value, float elapsed) {
  const std::string name(layer);
  const float frame =
      layer == "info_vp"
          ? book.Loop(name, elapsed)
          : book.IconFrame(name, int(std::to_string(value).size()));
  book.Draw(name, frame);
  for (int place = 1; place <= 1000000; place *= 10) {
    auto digits = std::to_string(place);
    auto p = book.Anchor(
        name, "p_vp_num_" + std::string(7 - digits.size(), '0') + digits + "_c",
        frame);
    book.DrawTile("choice_vp_num_" + LayerSuffix(value % 10), p);
    value /= 10;
    if (!value)
      break;
  }
}

// 横向卡片使用图集 117–120 的十三个定位点。滑动中的第 06 号属于旧行，
// 结束后由新选中项接管。无需解码不可见卡片，快速翻页不扫描全部纹理。
void RomMenu::State::DrawCustomList(AnimationBook& book, MenuOverlay& ui,
                                    float elapsed, float age) {
  auto& c = custom_;
  // 410、445 秒的右上角显示当前过滤范围。空列表仍允许切换过滤条件或角色。
  constexpr const char* kFilters[]{"filter_txt_all", "filter_txt_have",
                                   "filter_txt_none"};
  const char* filter = kFilters[int(c.filter)];
  float filter_frame = book.Loop(filter, elapsed);
  book.Draw(filter, filter_frame);
  if (ui.Hit(book.Anchor(filter, "filter_base", filter_frame))) {
    ui.clicked = false;
    CustomKey(SDLK_t);
  }
  if (c.items.empty()) {
    ui.Label(option_text_.Lookup(0x48, "No items"), 960, 796, 40, 750,
             kLabelInk);
    return;
  }
  const bool module = c.section == CustomSection::kModule;
  const int count = int(c.items.size());
  auto [layout, frame] = LayoutFrame(book, "choice_list", elapsed);
  const std::string moving =
      c.direction > 0 ? "choice_list_l" : "choice_list_r";
  const bool slide = c.direction && age < book.Length(moving);
  if (slide) {
    layout = moving;
    frame = age;
  }
  const int center = c.cursor - (slide ? c.direction : 0);
  int hit = -1;
  for (int i = 0; i < 13; ++i) {
    const int slot = i == 12 ? 6 : (i >= 6 ? i + 1 : i);
    const bool active = slot == 6;
    if (count < 13 && (slot - 6 < -(count / 2) || slot - 6 >= (count + 1) / 2))
      continue;
    auto p =
        book.Anchor(layout, "p_choice_base" + LayerSuffix(slot) + "_c", frame);
    if (p.alpha <= .001f || p.x < -180 || p.x > 2100)
      continue;
    const int index = ((center + slot - 6) % count + count) % count;
    const auto& item = c.items[index];
    const std::string layer = std::string("choice_list_") +
                              (module ? "mdl" : "itm") + "_base" +
                              (active ? "_sel" : "");
    // 普通卡片内部已带 0.8 的缩放。合成根层以卡片中心定位，选中和普通卡共享同一挂点。
    LayoutAnchor origin{p.x, p.y};
    origin.alpha = p.alpha;
    float sample = std::fmod(age, std::max(1.f, book.Length(layer)));
    book.Draw(layer, sample, origin);
    auto image = origin.Apply(book.Anchor(
        layer, module && !active ? "p_choice_mdl_pic_c" : "p_choice_itm_pic_c",
        sample));
    const SceneImage* thumb = nullptr;
    if (module)
      thumb = ModuleImage(item.outfit);
    else if (item.id >= 0) {
      thumb = CustomImage("cmnitm_thmb" + sprites::PvCode(item.id), "itm_img");
      if (!thumb && item.module >= 0)
        thumb = CustomImage("sel_md" + sprites::PvCode(item.module) + "cmn",
                            "md_img");
    }
    if (thumb) {
      // 445 秒的模型原图会延伸到半透明名称栏下方，由后绘的页脚遮盖。
      canvas_.DrawTile(thumb, image);
    } else if (item.random_hair) {
      auto code = c.looks[c.part].substr(0, 3);
      for (auto& ch : code)
        if (ch >= 'A' && ch <= 'Z')
          ch += 'a' - 'A';
      auto layer = "choice_list_hair_r" + code;
      book.Draw(book.Length(layer) > 0 ? layer : "choice_list_hair_rall", 0, p);
    } else if (item.id == -1 && !module) {
      static constexpr const char* kOriginal[]{
          "choice_list_item_head", "choice_list_item_face",
          "choice_list_item_neck", "choice_list_item_back"};
      book.Draw(c.section == CustomSection::kHair ? "list_hair_thumb_rfit"
                                                  : kOriginal[c.group],
                0, p);
    } else if (c.step != CustomStep::kConfirm)
      ui.Label(item.name, p.x, p.y, 24, 155, kLabelInk, .5f, p.alpha);
    if (module && item.outfit == c.recommended[c.part])
      book.Draw(active ? "choice_list_recommend_sel" : "choice_list_recommend",
                0, origin);
    if (item.equipped) {
      const std::string mark = std::string("choice_list_status_") +
                               (module ? "mdl" : "itm") + "_seticn" +
                               (active ? "_sel" : "");
      book.Draw(mark, 0, origin);
    }
    if (ui.Hit(p, 226, 216))
      hit = index;
  }
  const std::string name = module ? "name_plate_module"
                           : c.section == CustomSection::kHair
                               ? "name_plate_hair"
                           : c.group == 0 ? "name_plate_head"
                           : c.group == 1 ? "name_plate_face"
                           : c.group == 2 ? "name_plate_neck"
                                          : "name_plate_back";
  const float clock = book.Loop(name, elapsed);
  book.Draw(name, clock);
  auto box = book.Anchor(name, "p_item_name_c", clock);
  ui.Label(c.items[c.cursor].name, box.x, box.y, 32, box.w * box.sx,
           IM_COL32_WHITE, .5f, box.alpha);
  if (c.items[c.cursor].price > 0) {
    DrawCustomVp(book, "choice_list_status_prise_all", c.items[c.cursor].price,
                 elapsed);
    if (ui.Hit({960, 973, 460, 36})) {
      ui.clicked = false;
      CustomKey(SDLK_b);
    }
  }
  if (hit >= 0) {
    ui.clicked = false;
    if (hit == c.cursor)
      CustomKey(SDLK_RETURN);
    else
      CustomCursor(hit, 0);
  }
}

// 右侧只显示当前本地余额与已提交装备，临时预览不改变数值。
void RomMenu::State::DrawCustomInfo(AnimationBook& book, MenuOverlay& ui,
                                    float elapsed) {
  if (custom_.step != CustomStep::kSound)
    DrawCustomVp(book, "info_vp", library_.CustomVp(), elapsed);
  for (const std::string layer : {"info_song", "info_set"}) {
    float frame = book.Loop(layer, elapsed);
    book.Draw(layer, frame);
    if (layer == "info_song") {
      auto p = book.Anchor(layer, "p_song_lt", frame);
      // p_song_lt 是左上锚点，标题左对齐，文本 API 的纵坐标取行中心。
      ui.Label(library_.song_->title, p.x, p.y + p.h * .5f, 29, p.w, kLabelInk,
               0, p.alpha);
    } else {
      auto label = book.Anchor(layer, "p_info_set_c", frame);
      book.Draw("info_set_txt_01",
                book.IconFrame("info_set_txt_01", library_.custom_scope_ + 1),
                label);
      auto button = book.Anchor(layer, "key_help_icon_info_set", frame);
      book.Draw("info_set_icon_pc_parts", 0, button);
      ui.Label("F4", button.x, button.y, 25, button.w, kLabelInk, .5f,
               button.alpha);
      if (ui.Hit(button)) {
        ui.clicked = false;
        CustomKey(SDLK_F4);
      }
    }
  }
  if (custom_.step == CustomStep::kHome) {
    const float frame = book.Loop("info_custom", elapsed);
    book.Draw("info_custom", frame);
    for (int i = 0; i < 6; ++i) {
      auto p = book.Anchor("info_custom",
                           "p_item_name_" + LayerSuffix(i + 1) + "_c", frame);
      ui.Label(custom_.labels[i], p.x, p.y, 22, p.w, kLabelInk, .5f, p.alpha);
    }
  }
}

// 可购买项目及设计槽使用三行布局，其余使用两行。第三行只在有真实报价或可编辑槽时提供。
void RomMenu::State::DrawCustomConfirm(AnimationBook& book, MenuOverlay& ui,
                                       float elapsed) {
  const int count = ConfirmationRows();
  const char* panel = count == 3 ? "choice_conf_01" : "choice_conf_02";
  const float frame = book.Loop(panel, elapsed);
  book.Draw(panel, frame);
  for (int i = 0; i < count; ++i) {
    auto p =
        book.Anchor(panel, "p_choice_conf" + LayerSuffix(i + 1) + "_c", frame);
    std::string button = i == 0   ? "choice_plate_change"
                         : i == 1 ? "choice_plate_preview"
                         : custom_.section == CustomSection::kShirt
                             ? "sub_menu_08"
                             : "choice_plate_buy01";
    float value = i == custom_.answer ? book.Loop(button, elapsed, false)
                                      : book.Marker(button, "ed_in");
    book.Draw(button, value, p);
    if (ui.Hit(p, 884, 108)) {
      ui.clicked = false;
      custom_.answer = i;
      CustomKey(SDLK_RETURN);
      return;
    }
  }
}

// 录屏 406 秒的帮助栏。键帽由左右端片和中心片拼合，Q/E 各有独立点击范围。
void RomMenu::State::DrawCustomFooter(AnimationBook& book, MenuOverlay& ui,
                                      float elapsed) {
  bool home = custom_.step == CustomStep::kHome ||
              custom_.step == CustomStep::kSound ||
              custom_.step == CustomStep::kControls;
  const bool shirt = custom_.section == CustomSection::kShirt &&
                     (custom_.step == CustomStep::kList ||
                      custom_.step == CustomStep::kConfirm);
  // 430 秒的类别页在背景上直接绘制粉色标题，无额外的半透明横条。
  if (custom_.step == CustomStep::kControls ||
      (custom_.step == CustomStep::kSound && sound_.browsing))
    book.Draw("footer_back", 0);
  book.Draw(home || shirt ? "fotter01" : "fotter07", std::min(elapsed, 30.f));
  const auto p = book.Anchor("key_help_anm", "key_help",
                             book.Loop("key_help_anm", elapsed));
  float right = p.x + 910.f;
  float y = p.y;
  auto key = [&](std::string_view text, SDL_Keycode code) {
    const bool arrows = code == SDLK_LEFT;
    // 单个方向键的字形是三字节 UTF-8，键帽按实际按键数而非字节数计算。
    const float width = arrows ? 102.f
                        : (code == SDLK_UP || code == SDLK_DOWN)
                            ? 48.f
                            : 30 + 18 * float(text.size());
    float center = right - width * .5f;
    for (auto side : {"l", "c", "r"}) {
      const float x = side[0] == 'l'   ? center - width * .5f + 7
                      : side[0] == 'r' ? center + width * .5f - 7
                                       : center;
      book.DrawTile(
          std::string("keybs_p_") + side,
          {x, y, side[0] == 'c' ? width - 28 : 14, 38, 1, 1, p.alpha});
    }
    ui.Label(text, center, y, 34, width - 10, kLabelInk, .5f, p.alpha);
    if (ui.Hit({center, y, width, 48, 1, 1, p.alpha})) {
      ui.clicked = false;
      CustomKey(arrows && ui.mouse_x >= center ? SDLK_RIGHT : code);
    }
    right -= width + 12;
  };
  auto label = [&](int number, SDL_Keycode code) {
    const auto tile = "keytxt_p_" + LayerSuffix(number);
    const char* layout = number == 30 ? "key_help_pc_07"
                         : (number == 19 || number == 32 || number == 33)
                             ? "key_help_pc_08"
                         : number == 3  ? "key_help_pc_01"
                         : number == 34 ? "key_help_pc_10"
                                        : "key_help_pc_06";
    auto box = book.Anchor(layout, book.Prefix() + tile + ".pic", 15);
    box.x = right - box.w * .5f;
    box.y = y;
    box.alpha *= p.alpha;
    book.DrawTile(tile, box);
    if (ui.Hit(box)) {
      ui.clicked = false;
      CustomKey(code);
    }
    right -= box.w + 8;
  };
  label(1, SDLK_ESCAPE);
  key("Esc", SDLK_ESCAPE);
  // 预览只显示缩放、旋转与返回。素材使用 08 层，其他页面的确定键不在此层内。
  if (custom_.step == CustomStep::kPreview) {
    label(19, SDLK_RIGHT);
    key("←→", SDLK_LEFT);
    label(32, SDLK_DOWN);
    key("↓", SDLK_DOWN);
    label(33, SDLK_UP);
    key("↑", SDLK_UP);
    return;
  }
  label(2, SDLK_RETURN);
  key("Enter", SDLK_RETURN);
  if (shirt) {
    label(6, SDLK_F2);
    key("F2", SDLK_F2);
    return;
  }
  // 433–434 秒的设定页多出左右切换和帮助，候选音效页绑定逻辑按钮 8 的试听。
  if (custom_.step == CustomStep::kControls) {
    label(3, SDLK_RIGHT);
    key("←→", SDLK_LEFT);
    label(6, SDLK_F2);
    key("F2", SDLK_F2);
  }
  if (custom_.step == CustomStep::kSound && sound_.browsing) {
    label(34, SDLK_t);
    key("T", SDLK_t);
  }
  if (custom_.step != CustomStep::kPreview &&
      custom_.step != CustomStep::kSound &&
      custom_.step != CustomStep::kControls) {
    // 410 秒的确认弹窗保留完整底栏，但 Q/E、R 快捷键不能穿透弹窗。
    if (custom_.step == CustomStep::kConfirm)
      ui.clicked = false;
    label(28, SDLK_r);
    key("R", SDLK_r);
    if (custom_.step != CustomStep::kHome &&
        custom_.section != CustomSection::kShirt) {
      label(30, SDLK_t);
      key("T", SDLK_t);
    }
    label(29, SDLK_e);
    key("E", SDLK_e);
    key("Q", SDLK_q);
    label(6, SDLK_F2);
    key("F2", SDLK_F2);
  }
}

// 所有图层按一次 AET 提交排序。确认窗口独占输入；下层仍按开窗前的静止布局绘制。
void RomMenu::State::DrawCustom(MenuOverlay& ui, float elapsed, double time) {
  auto& bg = GetBook("nswgam_cmnbg");
  for (auto name : {"nswgam_cmnbg_bg", "rote_box", "bg_loop_obj",
                    "bg_loop_obj2", "bg_loop_obj3", "bg_loop_colorbox",
                    "bg_loop_box__f", "bg_loop_collar", "nswgam_cmnbg_bg_eff"})
    bg.Draw(name, bg.Loop(name, elapsed));
  auto& book = GetBook("nswgam_custom");
  auto& c = custom_;
  if (c.step == CustomStep::kShirtEditor) {
    // 画布占用 ImGui 前景层，系统弹窗期间暂停绘制与鼠标取样，避免遮挡和穿透。
    if (!library_.confirm_exit_ && shirt_editor_.Draw())
      CloseShirtEditor();
    return;
  }
  if (c.step == CustomStep::kSound) {
    if (!sound_.browsing)
      DrawCustomInfo(book, ui, elapsed);
    DrawHitSettings(book, ui, time);
    return DrawCustomFooter(book, ui, elapsed);
  }
  if (c.step == CustomStep::kControls) {
    DrawCustomControls(book, ui, time);
    return DrawCustomFooter(book, ui, elapsed);
  }
  float age = UseStaticLayout() ? 150.f : float((time - c.moved) * 60);
  float screen = UseStaticLayout() ? 150.f : float((time - c.opened) * 60);
  bool confirm = c.step == CustomStep::kConfirm;
  bool preview = c.step == CustomStep::kPreview;
  const bool clicked = ui.clicked;
  if (confirm || preview)
    ui.clicked = false;
  const int clicked_slot = DrawCustomActor(book, ui, time);
  if (!preview) {
    if (c.section == CustomSection::kShirt && c.step != CustomStep::kHome)
      DrawShirtSlots(book, ui, screen, age);
    else {
      DrawCustomInfo(book, ui, elapsed);
      if (c.step == CustomStep::kList || (confirm && !c.items.empty())) {
        book.Draw("bg02", book.Loop("bg02", confirm ? 20.f : screen));
        DrawCustomList(book, ui, confirm ? 20.f : screen, age);
      }
    }
    if (!confirm)
      DrawCustomRows(book, ui, screen);
  }
  if (confirm || preview)
    ui.clicked = clicked;
  if (confirm)
    DrawCustomConfirm(book, ui, screen);
  DrawCustomFooter(book, ui, elapsed);
  // 侧位牌在功能按钮后方。前景未消费点击时才切位，防止按下菜单边缘误换人。
  if (ui.clicked && clicked_slot >= 0) {
    ui.clicked = false;
    CustomKey(SDLK_1 + clicked_slot);
  }
}
}  // namespace anydiva
