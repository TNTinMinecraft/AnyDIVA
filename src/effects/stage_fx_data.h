#ifndef ANYDIVA_SRC_EFFECTS_STAGE_FX_DATA_H_
#define ANYDIVA_SRC_EFFECTS_STAGE_FX_DATA_H_

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "animation/rig_math.h"
#include "platform/number.h"
#include "resources/object_set.h"
#include "resources/rom.h"
#include "scene/scene.h"

namespace anydiva::stagefx {
using object::Check;
using rig::Vec;
using Texture = std::shared_ptr<const SceneImage>;
namespace fs = std::filesystem;

/// 返回本场绑定的舞台名。空串表示退出旧舞台的特效，nullopt 表示仅切换三维物件。
/// 场次由 CHANGE_FIELD 选择。几何缓存能沿用上一包，但没有舞台和三维轨的空场或
/// 二维场不应沿用它的天气和水面。不要根据视频开关或某一帧的可见物件数推断切场。
inline std::optional<std::string_view> EffectStage(const Song& song,
                                                   int field) {
  if (field <= 0)
    return std::string_view{};
  if (auto it = song.fields.find(field);
      it != song.fields.end() && !it->second.empty())
    return it->second;
  if (auto it = song.field_auth.find(field);
      it != song.field_auth.end() && !it->second.empty())
    return std::nullopt;
  return std::string_view{};
}

/// 预设键同时用于构造本地文件名，拒绝无前缀和包含路径分隔符的名称。
inline std::string PresetKey(std::string_view stage) {
  auto key = object::Lower(std::string(stage));
  if (!key.starts_with("stg") || key.size() == 3 ||
      key.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_") !=
          key.npos)
    return {};
  return key;
}

// Repeated entries such as emitter_list append their values in file order.
struct Table {
  std::map<std::string, std::vector<std::string>, std::less<>> props;

  explicit Table(const fs::path& path) {
    auto file = object::ReadFile(path, 16384);
    std::istringstream input(std::string(file.begin(), file.end()));
    for (std::string line; std::getline(input, line);) {
      std::istringstream row(line);
      std::string key, value;
      if (row >> key)
        while (row >> value)
          props[key].push_back(value);
    }
  }

  const std::string& Text(std::string_view key, size_t i = 0) const {
    auto it = props.find(key);
    Check(it != props.end() && i < it->second.size(),
          "Incomplete stage effect table");
    return it->second[i];
  }

  float Number(std::string_view key, size_t i = 0) const {
    auto& s = Text(key, i);
    float value{};
    auto [ptr, ec] = platform::FromChars(s.data(), s.data() + s.size(), value);
    Check(ec == std::errc{} && ptr == s.data() + s.size() &&
              std::abs(value) < 1.e6f,
          "Invalid stage effect value");
    return value;
  }

  Vec ReadVector(std::string_view key) const {
    return {Number(key), Number(key, 1), Number(key, 2)};
  }

  std::array<float, 4> Rgba(std::string_view key) const {
    return {Number(key), Number(key, 1), Number(key, 2), Number(key, 3)};
  }
};

struct Images {
  const Rom& rom;
  std::map<std::string, Texture> cache;
  std::vector<object::Bytes> directories;

  explicit Images(const Rom& r) : rom(r) {}

  object::Word Id(const std::string& name) {
    if (directories.empty())
      for (auto& path : TablePaths(rom, "objset/tex_db.bin"))
        directories.push_back(object::ReadFile(path, 32u << 20));
    for (auto it = directories.rbegin(); it != directories.rend(); ++it) {
      object::Reader db{*it};
      size_t offset = db.U(4), count = db.U(0);
      db.At(offset, count * 8);
      for (size_t i = 0; i < count; ++i) {
        size_t row = offset + 8 * i, pos = db.U(row + 4);
        if (pos && pos < it->size() && name.size() < it->size() - pos &&
            !(*it)[pos + name.size()] &&
            !std::memcmp(it->data() + pos, name.data(), name.size()))
          return db.U(row);
      }
    }
    throw std::runtime_error("Missing stage effect texture ID");
  }

  Texture Get(const std::string& name, const std::string& stem,
              bool shared_bank = false) {
    if (auto it = cache.find(name); it != cache.end())
      return it->second;
    auto key = Id(name);
    // Scene sets may contain 8x8 white placeholders. Use the full shared
    // PV bank; some older tables instead name a texture in an NS stage.
    auto base = stem.substr(0, stem.find('_'));
    if (auto s = base.rfind('s'); s != base.npos && s > 3)
      base.resize(s);
    std::vector<fs::path> paths;
    auto add = [&](std::string bank) {
      if (bank.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_") !=
          bank.npos)
        return;
      auto path = rom.Local("objset/" + bank + ".farc");
      if (object::Regular(path))
        paths.push_back(path);
    };
    if (shared_bank)
      add("effcmn");
    {
      add("stg" + base);
      if (name.starts_with("F_DIVA_STG")) {
        auto token = object::Lower(name.substr(10, name.find('_', 10) - 10));
        if (!token.empty() && token[0] >= '0' && token[0] <= '9')
          token = "ns" + token;
        if (token != base)
          add("stg" + token);
      }
      auto stage = rom.StagePath("stg" + stem);
      if (!stage.empty() &&
          std::find(paths.begin(), paths.end(), stage) == paths.end())
        paths.push_back(stage);
    }
    Texture fallback;
    for (const auto& path : paths) {
      object::ObjectFiles files(path);
      std::map<object::Word, object::ObjectFiles::Mip> maps;
      files.Textures(maps, 1024 * 1024);
      auto it = maps.find(key);
      if (it == maps.end())
        continue;
      auto& mip = it->second;
      object::Builder decoder;
      decoder.Image(key, mip.width, mip.height, mip.format, mip.data);
      if (decoder.scene.images.empty())
        continue;
      auto image =
          std::make_shared<SceneImage>(std::move(decoder.scene.images.front()));
      image->name = name;
      if (mip.width > 8 || mip.height > 8)
        return cache[name] = std::move(image);
      if (!fallback)
        fallback = std::move(image);
    }
    if (fallback)
      return cache[name] = std::move(fallback);
    throw std::runtime_error("Missing stage effect texture");
  }
};
}  // namespace anydiva::stagefx

#endif  // ANYDIVA_SRC_EFFECTS_STAGE_FX_DATA_H_
