// 无窗口只读验证。只使用传入目录，在内存中解码，不导出图片或改动用户文件。
#include <algorithm>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <iostream>
#include <memory>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

#include "actors/assets.h"
#include "actors/costume.h"
#include "resources/asset_io.h"
#include "resources/rom.h"
#include "sprites/song_art.h"
#include "sprites/sprites.h"
#include "sprites/sprites_aet.h"

namespace {
using namespace anydiva;

// 目录缺件和真实解码失败分开统计，避免把没有发包的索引当作解码通过。
struct Result {
  int missing = 0;
  int failures = 0;
  int thumbnails_used = 0;
  int unbound = 0;

  // 批量验证继续下一个独立资源。返回 false 表示缺件，解码错误由异常报告。
  template <class F>
  bool Try(std::string_view kind, const std::string& key, F test) {
    try {
      if (test())
        return true;
      ++missing;
      std::cerr << "missing " << kind << ' ' << key << '\n';
    } catch (const std::exception& e) {
      ++failures;
      std::cerr << "failed " << kind << ' ' << key << ' ' << e.what() << '\n';
    }
    return false;
  }
};

// 仅检查解码出的像素及尺寸，不创建 GPU 纹理。全零图不能当成有效缩略图。
void CheckImage(const SceneImage& image) {
  if (image.width <= 0 || image.height <= 0 ||
      image.rgba.size() != std::uint64_t(image.width) * image.height * 4 ||
      std::all_of(image.rgba.begin(), image.rgba.end(),
                  [](auto v) { return v == 0; }))
    throw std::runtime_error("invalid or blank image");
}

// 同时核对模板内部名和 DB 别名的源图、矩形与字节位置，防止只查到同图集中的其他图块。
bool SameTile(const sprites::Tile& a, const sprites::Tile& b) {
  return a.file == b.file && a.begin == b.begin && a.x == b.x && a.y == b.y &&
         a.width == b.width && a.height == b.height;
}

// 只使用构造的图块验证来源优先级、混合缺层与宽图留边，不依赖模组目录或编号。
void CheckJacketPriority() {
  using sprites::Atlas;
  using sprites::JacketSource;
  auto bytes = std::make_shared<sprites::File>();
  bytes->data.resize(32);
  for (std::size_t i = 0; i < bytes->data.size(); ++i)
    bytes->data[i] = static_cast<std::uint8_t>(i + 1);
  const sprites::Tile tile{0, 0, 4, 2, 4, 2, 2, bytes, 0, bytes->data.size()};
  Song song;
  song.id = 1;
  song.audio_path = "pv_2.ogg";
  int shared = 0, small = 0;
  bool primary = true;
  auto read = [&](const std::string& stem) -> Atlas {
    if (stem == "sel_pv001") {
      Atlas atlas{{"song_logo001", tile}};
      if (primary)
        atlas.emplace("song_jk001", tile);
      return atlas;
    }
    if (stem == "sel_pv002") {
      ++shared;
      return {{"song_jk002", tile}, {"song_bg002", tile}};
    }
    if (stem == "sel_pvtmb") {
      ++small;
      return {{"001", tile}};
    }
    return {};
  };
  auto direct = sprites::ResolveSongArt(song, read);
  primary = false;
  auto inherited = sprites::ResolveSongArt(song, read);
  if (direct.jacket != JacketSource::kOriginal || direct.layers.size() != 3 ||
      inherited.jacket != JacketSource::kSharedAudio ||
      inherited.layers.size() != 3 || small != 0)
    throw std::runtime_error("wrong direct or shared jacket selection");
  song.audio_path = "pv_2_mix.ogg";
  auto fallback = sprites::ResolveSongArt(song, read);
  if (fallback.jacket != JacketSource::kThumbnail ||
      !fallback.layers.contains("song_logo") || shared != 2 || small != 1)
    throw std::runtime_error("wrong jacket fallback");
  auto square = fallback.layers.at("song_jk").Decode();
  auto original = tile.Decode();
  if (square.width != 4 || square.height != 4 ||
      !std::equal(original.rgba.begin(), original.rgba.end(),
                  square.rgba.begin() + 16) ||
      !std::all_of(square.rgba.begin(), square.rgba.begin() + 16,
                   [](auto b) { return !b; }) ||
      !std::all_of(square.rgba.end() - 16, square.rgba.end(),
                   [](auto b) { return !b; }))
    throw std::runtime_error("thumbnail distorted or flipped");
  Atlas empty;
  if (sprites::ResolveSongArt(song, read, &empty).jacket != JacketSource::kNone)
    throw std::runtime_error("missing cover was invented");
}

// 按已合并曲库逐曲解码大图，未绑定原始图块时再走菜单共用音轨的封面回退。
void CheckCovers(const Rom& rom, Result& result) {
  auto thumbs = sprites::Load(rom.root, "sel_pvtmb");
  if (thumbs.empty() || rom.songs.empty())
    throw std::runtime_error("empty thumbnail atlas or song catalog");
  int decoded = 0;
  for (const auto& [key, tile] : thumbs)
    decoded += result.Try("thumbnail", key, [&] {
      CheckImage(tile.Decode());
      return true;
    });
  std::cout << "thumbnails=" << decoded << '/' << thumbs.size() << '\n';

  int covers = 0, direct = 0, aliases = 0, matches = 0;
  for (const auto& song : rom.songs) {
    auto id = sprites::PvCode(song.id);
    matches += thumbs.contains(id);
    covers += result.Try("cover", id, [&] {
      const auto atlas = sprites::Load(rom.root, "sel_pv" + id);
      const auto found = atlas.find("song_jk" + id);
      if (found == atlas.end()) {
        auto art = sprites::ResolveSongArt(
            song,
            [&](const auto& stem) { return sprites::Load(rom.root, stem); },
            &thumbs);
        const auto inherited = LoadCover(rom.root, song.id, song.audio_path);
        if (inherited.width == 0 || art.jacket == sprites::JacketSource::kNone)
          return false;
        CheckImage(inherited);
        auto displayed = art.layers.at("song_jk").Decode();
        if (displayed.width != inherited.width ||
            displayed.height != inherited.height ||
            displayed.rgba != inherited.rgba)
          throw std::runtime_error("selector and cover provider disagree");
        if (art.jacket == sprites::JacketSource::kThumbnail) {
          ++result.thumbnails_used;
          ++result.missing;
          std::cerr << "missing original cover " << id << " using thumbnail\n";
        }
      } else {
        CheckImage(found->second.Decode());
        ++direct;
        const auto clone = atlas.find("song_jk001");
        if (clone != atlas.end() && clone != found &&
            SameTile(found->second, clone->second))
          ++aliases;
      }
      return true;
    });
  }
  std::cout << "covers=" << covers - result.thumbnails_used << '/'
            << rom.songs.size() << " direct=" << direct
            << " aliases001=" << aliases << " thumbnail_matches=" << matches
            << " thumbnail_fallbacks=" << result.thumbnails_used
            << " displayed=" << covers << '/' << rom.songs.size() << '\n';
}

// 按合并后曲库保守收集潜在引用。任何难度、场次或显式 AET 名匹配都不能归入孤立索引。
std::set<std::string> BoundAnimationSets(const Rom& rom) {
  std::set<std::string> names;
  auto read_fields = [&](const FieldTable& fields) {
    for (const auto& [_, row] : fields)
      for (const auto& [key, value] : row) {
        if (!key.starts_with("aet_id_"))
          continue;
        auto name = sprites::Lower(value);
        if (name.starts_with("aet_gam_") && name.ends_with("_main"))
          names.insert(name.substr(4, name.size() - 9));
      }
  };
  for (const auto& song : rom.songs) {
    names.insert("gam_pv" + sprites::PvCode(song.id));
    if (auto it = song.display.find("set_name"); it != song.display.end()) {
      const auto& name = it->second;
      int id{};
      const char* end = name.data() + name.size();
      auto [ptr, ec] = std::from_chars(name.data(), end, id);
      if (ec == std::errc{} && ptr == end && id >= 0)
        names.insert("gam_pv" + sprites::PvCode(id));
    }
    read_fields(song.field_data);
    for (const auto& chart : song.charts)
      read_fields(chart.field_overrides);
  }
  return names;
}

// 仅枚举追加表实际声明的 AET 集和两个官方菜单对照项。多张表同名时按挂载结果实读一次。
void CheckAnimations(const Rom& rom, Result& result) {
  std::set<std::string> names{"nswgam_songselector", "nswgam_gallery"};
  auto tables = AssetTables(rom.Local("2d/aet_db.bin"));
  for (std::size_t i = 0; i < tables.size(); ++i) {
    result.Try("aet_table", std::to_string(i), [&] {
      const auto db = sprites::Read(tables[i], 32u << 20);
      const auto count = db.U32(0);
      const std::size_t offset = db.U32(4);
      constexpr std::size_t kStride = 20;
      if (count > 4096)
        throw std::runtime_error("invalid AET set count");
      db.Slice(offset, kStride * count);
      for (std::size_t j = 0; j < count; ++j) {
        const auto entry = db.U32(offset + kStride * j + 4);
        auto name = sprites::Lower(db.Name(entry));
        if (!name.starts_with("aet_") || name.size() <= 4)
          throw std::runtime_error("invalid AET set name");
        names.insert(name.substr(4));
      }
      return true;
    });
  }
  auto bound = BoundAnimationSets(rom);
  int decoded = 0;
  for (const auto& name : names) {
    auto path = sprites::AnimationPath(rom.root, name);
    if (!AssetIsFile(path) && name.starts_with("gam_pv") && name.size() > 6 &&
        name.find_first_not_of("0123456789", 6) == std::string::npos &&
        !bound.contains(name)) {
      ++result.unbound;
      ++result.missing;
      std::cerr << "missing unbound aet " << name << '\n';
      continue;
    }
    decoded += result.Try("aet", name, [&] {
      if (!AssetIsFile(path))
        return false;
      auto data = sprites::Read(path, 64u << 20);
      sprites::Bank bank(data);
      if (bank.comps.empty())
        throw std::runtime_error("empty AET compositions");
      return true;
    });
  }
  std::cout << "aet=" << decoded << '/' << names.size()
            << " mod_tables=" << tables.size()
            << " missing_unbound=" << result.unbound << '\n';
}

// 借用单个演出槽核对任意角色的造型键。只验证物件绑定和选人逻辑，不声称已渲染三维模型。
void CheckSelection(const Rom& rom, const Wardrobe& list,
                    const std::string& key) {
  auto outfit = ResolveCostume(rom, key);
  if (outfit.parts.empty())
    throw std::runtime_error("empty outfit");
  Song single;
  single.cast[0] = key.substr(0, 3);
  single.parts[0][0] = "BASE";
  if (ResolveCast(single, list, key).at(0) != key)
    throw std::runtime_error("selection changed");
}

// 同一套图标可对应多个参考造型。独立检查所有造型，再按真实模块编号去重解码头像。
void CheckModules(const Rom& rom, Result& result) {
  auto list = CostumeList(rom.root);
  const auto playable = LoadWardrobe(rom);
  if (playable.size() + playable.Unavailable().size() != list.size())
    throw std::runtime_error(
        "Wardrobe availability does not cover the catalog");
  for (const auto& [name, file] : playable.Unavailable())
    std::cerr << "missing body " << name << ' ' << file << '\n';
  std::cout << "body_candidates=" << playable.size() << '/' << list.size()
            << " unavailable=" << playable.Unavailable().size() << '\n';
  if (list.empty())
    throw std::runtime_error("empty wardrobe");
  std::set<int> portraits;
  int resolved = 0, labels = 0, high = 0, wide = 0;
  for (const auto& [key, name] : list) {
    resolved += result.Try("outfit", key, [&] {
      const int id = CostumeModule(list, key);
      if (id >= 0 && !name.ends_with("（参考图）")) {
        portraits.insert(id);
        auto label = AssetLabel(rom.root, "module", id);
        if (!label.empty()) {
          if (label != name)
            throw std::runtime_error("module label mismatch");
          ++labels;
        }
      }
      const int number = std::stoi(key.substr(4));
      high += number > 5000;
      wide += number > 9999;
      CheckSelection(rom, list, key);
      return true;
    });
  }
  int decoded = 0;
  for (int id : portraits) {
    auto code = sprites::PvCode(id);
    decoded += result.Try("portrait", code, [&] {
      auto atlas = sprites::Load(rom.root, "sel_md" + code + "cmn");
      auto found = atlas.find("md_img");
      if (found == atlas.end())
        return false;
      CheckImage(found->second.Decode());
      return true;
    });
  }
  std::cout << "outfits=" << resolved << '/' << list.size()
            << " above5000=" << high << " five_or_more_digits=" << wide
            << " module_labels=" << labels << " portraits=" << decoded << '/'
            << portraits.size() << '\n';
}

// 在固定角色的五类可换部件中检查挂载语言的名称，未声明覆盖时保留 ROM 默认标题。
void CheckItems(const Rom& rom, Result& result) {
  const auto list = CostumeList(rom.root);
  int matched = 0, labels = 0, items = 0;
  for (auto slot : {CostumeSlot::kHair, CostumeSlot::kHead, CostumeSlot::kFace,
                    CostumeSlot::kNeck, CostumeSlot::kBack}) {
    for (const auto& item : CostumeOptions(list, "MIK:001", slot)) {
      ++items;
      auto label = AssetLabel(rom.root, "customize", item.id);
      if (label.empty())
        continue;
      ++labels;
      matched += result.Try("customize", std::to_string(item.id), [&] {
        if (label != item.name)
          throw std::runtime_error("item label mismatch");
        return true;
      });
    }
  }
  std::cout << "MIK_items=" << items << " item_labels=" << matched << '/'
            << labels << '\n';
}

// 与程序共用 ROM 挂载。默认允许选装包缺件，严格模式下缺件和解码错误均返回失败。
int Probe(int argc, char** argv) {
  AssetOptions options;
  bool strict = false;
  for (int i = 2; i < argc; ++i) {
    const std::string_view arg(argv[i]);
    if (arg == "--mods")
      options.mods = true;
    else if (arg == "--no-mods")
      options.mods = false;
    else if (arg == "--strict")
      strict = true;
    else if (arg == "--lang" && i + 1 < argc)
      options.language = argv[++i];
    else if (arg == "--mods-dir" && i + 1 < argc)
      options.mods_dir = argv[++i];
    else
      return 2;
  }
  CheckJacketPriority();
  const Rom rom = Rom::Open(argv[1], options);
  Result result;
  std::cout << "songs=" << rom.songs.size()
            << " warnings=" << rom.warnings.size() << '\n';
  CheckCovers(rom, result);
  CheckAnimations(rom, result);
  CheckModules(rom, result);
  CheckItems(rom, result);
  std::cout << "missing=" << result.missing << " failures=" << result.failures
            << " unresolved="
            << result.missing - result.unbound - result.thumbnails_used << '\n';
  return result.failures || (strict && result.missing) ? 1 : 0;
}
}  // namespace

int main(int argc, char** argv) {
  try {
    int code = argc < 2 ? 2 : Probe(argc, argv);
    if (code == 2)
      std::cerr << "usage: mod_presentation_probe ROM [--mods|--no-mods] "
                   "[--mods-dir DIR] [--lang LANG] [--strict]\n";
    return code;
  } catch (const std::exception& e) {
    std::cerr << "probe failed " << e.what() << '\n';
    return 1;
  }
}
