#include "scene/render_params.h"

#include <bit>
#include <limits>
#include <utility>

#include "resources/a3da.h"
#include "resources/archive.h"
#include "resources/asset_io.h"

namespace anydiva {
namespace {

using namespace a3da;
using RGB = RenderParams::RGB;
using RGBA = RenderParams::RGBA;

// 原版的两个灯光索引与角色画风分别求值。缺少专属探针时，只有 FT
// 线性色调路径允许复用同配置的环境图，MM 保留本槽的默认探针。
struct LightingSet {
  std::array<RenderParams, 2> slots;
  std::shared_ptr<const IblProbe> linear_fallback;

  /// 按 X 与 b9 选择原始灯组。返回副本，可继续叠加 A3DA、预设与 ADP。
  RenderParams Select(bool toon, bool alternate_lighting) const {
    RenderParams p = slots[toon && alternate_lighting];
    if (!toon && linear_fallback)
      p.probe = linear_fallback;
    return p;
  }
};

using Focus = std::array<float, 4>;
// 269A20 在查不到指定行时返回 DAD860，不继承前一个预设。
constexpr Focus kDefaultFocus{0.f, 100.f, 2.f, 0.f};

std::string Lower(std::string s) {
  for (char& c : s)
    if (c >= 'A' && c <= 'Z')
      c += 'a' - 'A';
  return s;
}

RGB Unit(RGB v, RGB fallback) {
  float n = std::hypot(v[0], v[1], v[2]);
  if (!(n > 1e-5f && std::isfinite(n)))
    return fallback;
  for (auto& x : v)
    x /= n;
  return v;
}

std::string ReadText(const fs::path& path) {
  std::error_code ec;
  if (!AssetIsFile(path, ec))
    return {};
  auto size = AssetSize(path, ec);
  if (ec || size > 256u * 1024u)
    return {};
  std::string data(std::size_t(size), '\0');
  AssetInput in(path, std::ios::binary);
  if (!in.read(data.data(), std::streamsize(data.size())))
    return {};
  if (data.starts_with("\xef\xbb\xbf"))
    data.erase(0, 3);
  return data;
}

Text Take(Text& s, char sep) {
  auto pos = s.find(sep);
  auto word = s.substr(0, pos);
  s.remove_prefix(pos == Text::npos ? s.size() : pos + 1);
  if (word.ends_with('\r'))
    word.remove_suffix(1);
  return word;
}

template <class F>
void Rows(Text data, F parse, bool csv = false) {
  while (!data.empty()) {
    auto line = Take(data, '\n');
    std::array<Text, 20> cells{};
    size_t n = 0;
    while (!line.empty() && n < cells.size()) {
      if (csv)
        cells[n++] = Take(line, ',');
      else {
        auto begin = line.find_first_not_of(" \t");
        if (begin == Text::npos)
          break;
        line.remove_prefix(begin);
        auto sep = line.find_first_of(" \t");
        cells[n++] = line.substr(0, sep);
        if (sep == Text::npos)
          break;
        line.remove_prefix(sep + 1);
      }
    }
    if (n < 2)
      continue;
    try {
      parse(cells);
    } catch (const std::invalid_argument&) {
    }
  }
}

RGB Triple(const std::array<Text, 20>& w, int start = 1) {
  return {Number(w[start]), Number(w[start + 1]), Number(w[start + 2])};
}

void Glow(RenderParams& p, Text text) {
  Rows(text, [&](auto& w) {
    auto key = w[0];
    if (key == "sigma")
      p.bloom_sigma = Triple(w);
    else if (key == "intensity")
      p.bloom_intensity = Triple(w);
    else if (key == "flare")
      p.flare = Triple(w);
    else if (key == "exposure")
      p.exposure = std::clamp(Number(w[1]), .1f, 4.f);
    else if (key == "gamma")
      p.gamma = std::clamp(Number(w[1]), .5f, 2.5f);
    else if (key == "saturate_coef")
      p.saturation = std::clamp(Number(w[1]), 0.f, 2.f);
    else if (key == "saturate_power")
      p.saturation_power = std::clamp(Integer(w[1], 1), 0, 4);
    else if (key == "auto_exposure")
      p.auto_exposure = w[1] == "1";
    else if (key == "tone_map_method")
      p.tone_map = std::clamp(Integer(w[1], 0), 0, 2);
    else if (key == "fade_color") {
      p.fade_color = {Number(w[1]), Number(w[2]), Number(w[3]), Number(w[4])};
      int mode = Integer(w[5], 0);
      if (static_cast<unsigned>(mode) <= 2)
        p.fade_mode = mode;
    } else if (key == "tone_transform") {
      auto low = Triple(w), high = Triple(w, 4);
      // 和 DSC TONE_TRANS 一样，将输入黑白点映射到 [0,1]。原版 tone_map
      // 常量 cb1[2..3] 分别存斜率和截距。任一通道退化时整体还原为恒等映射。
      for (int i = 0; i < 3; ++i) {
        const float width = high[i] - low[i];
        if (std::abs(width) < .0001f) {
          p.tone_scale = {1, 1, 1};
          p.tone_offset = {};
          break;
        }
        p.tone_scale[i] = 1.f / width;
        p.tone_offset[i] = -low[i] / width;
      }
    }
  });
}

void Fog(RenderParams& p, Text text) {
  RenderParams::Fog current;
  int group = -1;
  bool active = false;
  Rows(text, [&](auto& w) {
    if (w[0] == "group_start") {
      group = Integer(w[1]);
      current = {};
      active = false;
    } else if (group < 0 || group > 1)
      return;
    else if (w[0] == "type")
      active = w[1] != "0";
    else if (w[0] == "density")
      current.density = std::clamp(Number(w[1]), 0.f, 1.f);
    else if (w[0] == "linear") {
      current.start = Number(w[1]);
      current.end = Number(w[2]);
    } else if (w[0] == "color")
      current.color = Triple(w);
    else if (w[0] == "group_end") {
      if (!active || std::abs(current.end - current.start) < 1e-5f)
        current = {};
      (group == 0 ? p.depth_fog : p.height_fog) = current;
      group = -1;
    }
  });
}

// 先看静态舞台灯在 TXT 中的原始长度，再做归一化。原版 26148、9107
// 的单位向量使用探针方向，而 12649、PV413 p01–p04 的非单位位置保留
// TXT 方向。容差只覆盖六位小数的写入误差，镜头 LIGHT 不参与此推断。
RGB StageDirection(const RenderParams& p, const RGB& point, RGB fallback) {
  const auto direction = Unit(point, fallback);
  const float length = std::hypot(point[0], point[1], point[2]);
  if (p.stage_probe && std::abs(length - 1.f) < 1e-5f)
    return Unit(p.probe->directions[1], direction);
  return direction;
}

// 读取主灯组。舞台静态值先于镜头覆盖加载，太阳槽保留世界坐标。
void Light(RenderParams& p, Text text, bool shot = false) {
  bool group = false;
  int id = -1, type = 0;
  std::optional<RGB> point, normal;
  RGBA ambient{}, diffuse{}, specular{};
  ActorLight* target = nullptr;
  ActorLight current;
  Rows(text, [&](auto& w) {
    if (w[0] == "group_start") {
      group = w[1] == "0";
      return;
    }
    if (!group)
      return;
    if (w[0] == "group_end")
      group = false;
    else if (w[0] == "id_start") {
      id = Integer(w[1]);
      type = 0;
      point.reset();
      normal.reset();
      ambient = p.reflect_ambient;
      diffuse = p.reflect_diffuse;
      specular = p.reflect_specular;
      target = id == 0   ? &p.character
               : id == 1 ? &p.stage
               : id == 2 ? &p.sun
               : id == 6 ? &p.fill
                         : nullptr;
      if (target)
        current = id == 6 ? ActorLight{{0, 0, 1}, {}} : *target;
      if (id == 4)
        ambient = {p.shadow_ambient[0], p.shadow_ambient[1],
                   p.shadow_ambient[2], 1};
      if (id == 5) {
        diffuse = p.char_color0;
        specular = p.char_color1;
      }
    } else if (id < 0 || id > 6)
      return;
    else if (w[0] == "type")
      type = Integer(w[1]);
    else if (w[0] == "position")
      point = Triple(w);
    else if (w[0] == "spot_direction")
      normal = Triple(w);
    else if (w[0] == "tonecurve" && id == 6)
      current.tone_curve = Triple(w);
    else if (w[0] == "ambient" || w[0] == "diffuse" || w[0] == "specular") {
      if (target) {
        auto& rgb = w[0] == "ambient"   ? current.ambient
                    : w[0] == "diffuse" ? current.diffuse
                                        : current.specular;
        rgb = Triple(w);
      } else {
        auto& out = w[0] == "ambient"   ? ambient
                    : w[0] == "diffuse" ? diffuse
                                        : specular;
        out = {Number(w[1]), Number(w[2]), Number(w[3]),
               w[4].empty() ? float(id != 5) : Number(w[4])};
      }
    } else if (w[0] == "id_end") {
      if (target && type == 1) {
        if (point) {
          if (id == 2)
            current.direction = *point;
          else if (id == 1 && !shot)
            current.direction = StageDirection(p, *point, current.direction);
          else
            current.direction = Unit(*point, current.direction);
          current.animated |= shot;
        }
        current.loaded = true;
        *target = current;
      } else if (id == 2)
        p.sun = ActorLight{{}, {}};
      else if (id == 6)
        p.fill = ActorLight{{0, 1, 0}, {}};
      if (id == 5) {
        p.char_color0 = type == 1 ? diffuse : RGBA{};
        p.char_color1 = type == 1 ? specular : RGBA{};
      }
      if (id == 4)
        p.shadow_ambient = type == 1 ? RGB{ambient[0], ambient[1], ambient[2]}
                                     : RGB{.4f, .4f, .4f};
      if (id == 3) {
        if (type != 3) {
          p.reflect_ambient = p.reflect_diffuse =
              p.reflect_specular = {0, 0, 0, 1};
          p.clip_plane = {0, -1, 0, 0};
        } else {
          p.reflect_ambient = ambient;
          p.reflect_diffuse = diffuse;
          p.reflect_specular = specular;
          if (normal && point) {
            auto n = Unit(*normal, {0, 1, 0});
            p.clip_plane = {
                -n[0], -n[1], -n[2],
                n[0] * (*point)[0] + n[1] * (*point)[1] + n[2] * (*point)[2]};
          }
        }
      }
      id = -1;
    }
  });
}

// Scene 常量第 30 行来自 FACE.offset。原版 0x432170–0x4321D2 只读取首个浮点数，
// X 是指数饱和的基础补光，Y 是背光时的线性增量。缺少有效 offset 时保留已有舞台值。
void Face(RenderParams& p, Text data) {
  Rows(data, [&](const auto& w) {
    if (w[0] != "offset")
      return;
    const float offset = Number(w[1]);
    const float base = 1.f - std::exp(-.45f * offset);
    if (std::isfinite(base))
      p.face_fill = {float(.2 * base), float(.06 * std::max(0.f, offset))};
  });
}

// 同一次加载中共享同名 IBL 探针，避免多个场次重复解码。
struct Probes {
  const Rom& rom;
  std::map<fs::path, std::shared_ptr<const IblProbe>> cache;
  std::map<std::string, std::vector<std::string>> matching_profiles;

  std::shared_ptr<const IblProbe> Get(const std::string& name, bool toon) {
    for (int style = toon; style >= 0; --style) {
      auto path = rom.root / (style ? "ibl_npr" : "ibl") / (name + ".ibl");
      auto [it, added] = cache.try_emplace(path);
      if (added)
        it->second = IblProbe::Read(path);
      if (it->second)
        return it->second;
    }
    return {};
  }

  // 在缺少线性场景探针时按 ROM 中的完整辉光配置建立候选表。同一演出只扫描一次。
  // 先比较文件长度，再读文本，避免解码无关的立方图。排序使等价候选跨文件系统稳定。
  const std::vector<std::string>& Candidates(const std::string& profile) {
    auto [it, added] = matching_profiles.try_emplace(profile);
    if (!added)
      return it->second;
    const auto dir = rom.Local("light_param");
    if (!AssetIsDirectory(dir))
      return it->second;
    for (const auto& path : AssetFiles(dir)) {
      const auto stem = path.stem().string();
      if (!stem.starts_with("glow_") || path.extension() != ".txt")
        continue;
      std::error_code stat_error;
      if (AssetSize(path, stat_error) == profile.size() && !stat_error &&
          ReadText(path) == profile)
        it->second.push_back(stem.substr(5));
    }
    std::sort(it->second.begin(), it->second.end());
    return it->second;
  }

  // 在完整配置相同的候选中进一步比较烘焙主光方向。没有匹配时返回空，保留默认探针。
  std::shared_ptr<const IblProbe> Linear(const RenderParams& p,
                                         const std::string& profile) {
    if (!p.character.loaded || profile.empty() || p.tone_map != 1 ||
        p.auto_exposure)
      return {};
    float best = 1e-8f;
    std::shared_ptr<const IblProbe> result;
    for (const auto& name : Candidates(profile)) {
      if (auto candidate = Get(name, false)) {
        float error = 0;
        for (int i = 0; i < 3; ++i) {
          float d = p.character.direction[i] - candidate->directions[0][i];
          error += d * d;
        }
        if (error < best) {
          result = candidate;
          best = error;
        }
      }
    }
    return result;
  }
};

// 纯背景场使用 ROM 独立的环境名，不在舞台数据库中查找虚构的模型包。
constexpr char kSpriteEnvironment[] = "AETBACK";

LightingSet StageBase(Probes& probes, const std::string& stage) {
  const auto& rom = probes.rom;
  LightingSet pair;
  const bool backdrop = stage == kSpriteEnvironment;
  if ((!backdrop && !stage.starts_with("STG")) || stage.size() > 128 ||
      stage.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_") !=
          std::string::npos)
    return pair;
  auto stem = backdrop ? stage : stage.substr(3), parent = stem;
  if (auto pos = stem.rfind('_'); pos != std::string::npos) {
    auto variant = stem.substr(pos + 1);
    if (variant == "SNOW" || variant == "NOSNOW" || variant == "RAIN" ||
        (variant.starts_with("CLONE") &&
         variant.find_first_not_of("0123456789", 5) == std::string::npos))
      parent.resize(pos);
  }
  auto info = backdrop ? nullptr : rom.FindStage(stage);
  stem = Lower(stem);
  parent = Lower(parent);
  for (int style = 0; style < 2; ++style) {
    auto& p = pair.slots[style];
    p.stage_row = info ? info->row_index : -1;
    p.reflection = info && info->has_reflect;
    p.stage_only_reflection = info && info->stage_only_reflection;
    auto read = [&](const std::string& prefix) {
      for (auto& name : {stem, parent}) {
        for (int i = style; i >= 0; --i) {
          auto dir = i ? "light_param_npr" : "light_param";
          auto data = ReadText(rom.root / dir / (prefix + name + ".txt"));
          if (!data.empty())
            return data;
        }
        if (parent == stem)
          break;
      }
      return std::string{};
    };
    p.probe = probes.Get(stem, style);
    if (!p.probe && parent != stem)
      p.probe = probes.Get(parent, style);
    if (p.probe) {
      p.stage_probe = true;
      for (int i = 0; i < 2; ++i) {
        auto& key = i ? p.stage : p.character;
        key.direction = Unit(p.probe->directions[i], key.direction);
        key.diffuse = key.specular = {1, 1, 1};
        key.ambient = {};
        key.loaded = true;
      }
    }
    Light(p, read("light_"));
    Face(p, read("face_"));
    Fog(p, read("fog_"));
    auto profile = read("glow_");
    Glow(p, profile);
    if (!p.probe && !style)
      pair.linear_fallback = probes.Linear(p, profile);
    if (!p.probe)
      p.probe = probes.Get("tst", style);
    if (!p.probe)
      p.probe = IblProbe::Neutral();
  }
  return pair;
}

struct Cut {
  std::string direct, mist, post, fill;

  // FOG、GLOW、FACE 只叠加在当前场次的副本上，不随 LIGHT 进入后续场次。
  void ApplyEffects(RenderParams& p) const {
    Fog(p, mist);
    Glow(p, post);
    Face(p, fill);
  }
};

// 只在构建时间轴时借用舞台表和归档文本。写入 Shot 的参数是独立快照，跳转与风格切换不依赖播放历史。
struct StageLighting {
  const LightingSet* stage{};
  LightingSet active;
  Text normal_light;
  std::size_t first_field{};

  // 同一舞台的缺省 LIGHT 保留最近一次灯光。换舞台后从自身探针和静态灯开始，返回旧舞台也重新开始。
  void Enter(const LightingSet& base, std::size_t ordinal) {
    if (stage == &base)
      return;
    stage = &base;
    active = base;
    normal_light = {};
    first_field = ordinal;
  }

  // 普通 LIGHT 同时作为两种风格的基础。仅有 NPR 覆盖时，在最近普通灯上重建 MM，避免旧 NPR 残留。
  LightingSet TakeSnapshot(const Cut& normal, const Cut& npr) {
    if (!normal.direct.empty()) {
      normal_light = normal.direct;
      active = stage ? *stage : LightingSet{};
      for (auto& p : active.slots)
        Light(p, normal_light, true);
    }
    if (!npr.direct.empty()) {
      if (normal.direct.empty()) {
        active.slots[1] = stage ? stage->slots[1] : RenderParams{};
        Light(active.slots[1], normal_light, true);
      }
      Light(active.slots[1], npr.direct, true);
    }
    auto result = active;
    for (auto& p : result.slots)
      normal.ApplyEffects(p);
    npr.ApplyEffects(result.slots[1]);
    return result;
  }
};

std::map<int, Cut> ReadCuts(const Rom& rom, const std::string& pv, bool toon) {
  auto path = rom.root / (toon ? "light_param_npr" : "light_param") /
              ("light_" + pv + ".farc");
  std::map<int, Cut> cuts;
  std::error_code ec;
  if (!AssetIsFile(path, ec))
    return cuts;
  try {
    auto marker = "_" + Upper(pv) + "_C";
    for (auto& member : ArchiveNames(path)) {
      auto name = Upper(member);
      auto k = name.find(marker);
      if (k == Text::npos || !name.ends_with(".TXT"))
        continue;
      auto start = k + marker.size();
      auto key = Text(name).substr(0, k);
      if (key != "LIGHT" && key != "GLOW" && key != "FOG" && key != "FACE")
        continue;
      int id = Integer(Text(name).substr(start, name.size() - 4 - start));
      if (id < 0)
        continue;
      try {
        auto bytes = ArchiveRead(path, member);
        if (bytes.empty() || bytes.size() > 256 * 1024)
          continue;
        auto& cut = cuts[id];
        auto& dst = key == "LIGHT"  ? cut.direct
                    : key == "GLOW" ? cut.post
                    : key == "FACE" ? cut.fill
                                    : cut.mist;
        dst.assign(reinterpret_cast<const char*>(bytes.data()), bytes.size());
      } catch (const std::runtime_error&) {
      }
    }
  } catch (const std::runtime_error&) {
  }
  return cuts;
}

// A3DA 显式 type=0 表示零值，缺失通道则继承先前设置。直接跳入片段中部时也遵循此规则。
struct Channel {
  Curve curve;
  float repeat = 0;
  bool present = false;

  void Read(const Props& props, const std::string& name) {
    if (!props.contains(name + ".type"))
      return;
    curve = Curve(props, name);
    if (Get(props, name + ".ep_type_post") == "2")
      repeat = Number(Get(props, name + ".max", "0"));
    present = true;
  }

  float At(double f, float fallback, double cut = kForever) const {
    if (!present)
      return fallback;
    if (repeat > 0 && f >= repeat)
      f = std::fmod(f, repeat);
    float value = curve.At(f, cut);
    return std::isfinite(value) ? value : fallback;
  }
};

// 灯光片段和镜头归档都可以携带曝光与饱和度。每个通道独立覆盖，不存在和显式零值不同。
struct CameraAuxiliary {
  Channel exposure, automatic, gamma, saturation;

  void Read(const Props& props) {
    exposure.Read(props, "camera_auxiliary.exposure");
    automatic.Read(props, "camera_auxiliary.auto_exposure");
    gamma.Read(props, "camera_auxiliary.gamma");
    saturation.Read(props, "camera_auxiliary.saturate");
  }

  // 两种归档均按局部帧采样，只有按镜头采样时需要约束到下次切镜的帧号。
  void Apply(RenderParams& p, double t, double cut = kForever) const {
    // 镜头的显式零曝光是黑场。没有通道时原样保留舞台值。
    if (exposure.present) {
      p.exposure = std::clamp(exposure.At(t, p.exposure, cut), 0.f, 16.f);
      p.authored_exposure = true;
    }
    p.auto_exposure = automatic.At(t, p.auto_exposure ? 1 : 0, cut) > .5f;
    p.gamma = std::clamp(gamma.At(t, p.gamma, cut), .1f, 4.f);
    p.saturation = std::clamp(saturation.At(t, p.saturation, cut), 0.f, 4.f);
  }
};

// 单段 A3DA 灯光与曝光轨，缺失通道沿用场次快照。
struct Optics {
  using Triple = std::array<Channel, 3>;

  struct Direct {
    bool present = false;
    Triple direction, ambient, diffuse, specular, tone;
  };

  std::array<Direct, 4> lights;
  double begin{}, size{};
  CameraAuxiliary auxiliary;
  Channel alpha;
  Triple sigma, intensity, flare, fade, ambient, fog_color[2], fog_range[2];

  void Load(Text text) {
    Props props;
    Lines(text, [&](Text k, Text v) {
      if (k.starts_with("light.") || k.starts_with("camera_auxiliary.") ||
          k.starts_with("fog.") || k.starts_with("post_process.") ||
          k.starts_with("play_control."))
        props[k] = v;
    });
    auto rgb = [&](Triple& dst, const std::string& name,
                   Text components = "rgb") {
      for (int i = 0; i < 3; ++i)
        dst[i].Read(props, name + "." + components[i]);
    };
    begin = Number(Get(props, "play_control.begin", "0"));
    size = Number(Get(props, "play_control.size", "0"));
    auxiliary.Read(props);
    rgb(sigma, "post_process.Ambient");
    rgb(intensity, "post_process.Diffuse");
    rgb(fade, "post_process.Specular");
    alpha.Read(props, "post_process.Specular.a");
    flare[0].Read(props, "post_process.lens_flare");
    flare[1].Read(props, "post_process.lens_shaft");
    flare[2].Read(props, "post_process.lens_ghost");
    for (int i = 0; i < 8; ++i) {
      auto prefix = "light." + std::to_string(i) + ".";
      int id = Integer(Get(props, prefix + "id"));
      if (id == 4)
        rgb(ambient, prefix + "Ambient");
      if (id != 0 && id != 1 && id != 2 && id != 6)
        continue;
      auto& direct = lights[id == 6 ? 3 : id];
      direct.present = true;
      rgb(direct.direction, prefix + "position.trans", "xyz");
      rgb(direct.ambient, prefix + "Ambient");
      rgb(direct.diffuse, prefix + "Diffuse");
      rgb(direct.specular, prefix + "Specular");
      if (id == 6)
        rgb(direct.tone, prefix + "Incandescence");
    }
    for (int i = 0; i < 3; ++i) {
      auto prefix = "fog." + std::to_string(i) + ".";
      int id = Integer(Get(props, prefix + "id"));
      if (id < 0 || id > 1)
        continue;
      rgb(fog_color[id], prefix + "Diffuse");
      auto& range = fog_range[id];
      range[0].Read(props, prefix + "density");
      range[1].Read(props, prefix + "start");
      range[2].Read(props, prefix + "end");
    }
  }

  void Sample(RenderParams& p, double t) const {
    auto rgb = [&](const Triple& src, auto& dst) {
      for (int i = 0; i < 3; ++i)
        dst[i] = src[i].At(t, dst[i]);
    };
    auxiliary.Apply(p, t);
    rgb(sigma, p.bloom_sigma);
    rgb(intensity, p.bloom_intensity);
    rgb(flare, p.flare);
    rgb(fade, p.fade_color);
    p.fade_color[3] = std::clamp(alpha.At(t, p.fade_color[3]), 0.f, 1.f);
    rgb(ambient, p.shadow_ambient);
    ActorLight* slots[]{&p.character, &p.stage, &p.sun, &p.fill};
    for (int i = 0; i < 4; ++i) {
      auto& clip = lights[i];
      if (!clip.present)
        continue;
      auto& light = *slots[i];
      if (i == 3 && !light.loaded)
        light.direction = {0, 0, 1};
      auto pos = light.direction;
      rgb(clip.direction, pos);
      light.direction = i == 2 ? pos : Unit(pos, light.direction);
      rgb(clip.ambient, light.ambient);
      rgb(clip.diffuse, light.diffuse);
      rgb(clip.specular, light.specular);
      if (i == 3)
        rgb(clip.tone, light.tone_curve);
      light.animated = light.loaded = true;
    }
    SampleFog(p, t);
  }

  /// A3DA 只写存在的通道。后续片段未声明雾时，保留同舞台上一次写入。
  void SampleFog(RenderParams& p, double frame) const {
    for (int i = 0; i < 2; ++i) {
      auto& f = i ? p.height_fog : p.depth_fog;
      for (int k = 0; k < 3; ++k)
        f.color[k] = fog_color[i][k].At(frame, f.color[k]);
      f.density = std::clamp(fog_range[i][0].At(frame, f.density), 0.f, 1.f);
      f.start = fog_range[i][1].At(frame, f.start);
      f.end = fog_range[i][2].At(frame, f.end);
      if (std::abs(f.end - f.start) < 1e-5f)
        f.density = 0;
    }
  }
};

template <class List>
auto After(const List& list, double seconds) {
  return std::upper_bound(
      list.begin(), list.end(), seconds,
      [](double t, const auto& cue) { return t < cue.time; });
}

// 2D3756 和 2D377C 分别写开关与四个参数。即便禁用，下一过渡仍需要这些值。
struct FocusState {
  Focus value{};
  bool enabled{};
};

// 镜头景深曲线。dof 依次存放开关、焦点 XYZ、范围、模糊量与强度。
struct CameraOptics {
  CameraAuxiliary auxiliary;
  bool has_dof{};
  std::array<Curve, 7> dof;
  TransformTrack root;
  std::array<Curve, 3> eye;

  // 焦点采用世界坐标。眼点在 camera_root 下，须先读取父变换才能计算距离。
  void Load(Text data) {
    has_dof = data.find("dof.rot.z.type") != Text::npos;
    if (!has_dof && data.find("camera_auxiliary.") == Text::npos)
      return;
    Props p;
    Lines(data, [&](Text k, Text v) {
      if (k.starts_with("camera_auxiliary.") ||
          (has_dof &&
           (k.starts_with("dof.") || k.starts_with("camera_root.0."))))
        p[k] = v;
    });
    auxiliary.Read(p);
    if (!has_dof)
      return;
    dof[0] = Curve(p, "dof.rot.z");
    root.Read(p, "camera_root.0.");
    for (int i = 0; i < 3; ++i) {
      std::string axis = std::string("trans.") + "xyz"[i];
      dof[1 + i] = Curve(p, "dof." + axis);
      eye[i] = Curve(p, "camera_root.0.view_point." + axis);
    }
    dof[4] = Curve(p, "dof.scale.x");
    dof[5] = Curve(p, "dof.rot.x");
    dof[6] = Curve(p, "dof.rot.y");
  }

  // 与主镜头共用局部帧和切镜边界，从眼点到焦点的距离以世界单位计算。
  FocusState Sample(double f, double cut) const {
    const auto position = CameraPoint(root.Transform(f, cut), eye, f, cut);
    RGB delta;
    for (int i = 0; i < 3; ++i)
      delta[i] = dof[1 + i].At(f, cut) - position[i];
    return {{std::hypot(delta[0], delta[1], delta[2]), dof[4].At(f, cut),
             dof[5].At(f, cut), dof[6].At(f, cut)},
            std::abs(dof[0].At(f, cut)) > 1e-6f};
  }
};

// 依照演出位置选择对应 BASE 变体。相机景深索引与镜头编号保持一致。
std::map<int, CameraOptics> Cameras(const Rom& rom, const Song& song) {
  std::map<int, CameraOptics> result;
  auto stem = "CAMPV" + Id3(song.id), base = stem + "_BASE";
  Clips file(rom.root / "auth_3d" / (stem + ".farc"));
  std::string main = base;
  for (auto& [key, value] : song.camera_overrides) {
    if (!key.ends_with(".name"))
      continue;
    auto field = [&](const char* suffix) -> Text {
      auto it =
          song.camera_overrides.find(key.substr(0, key.size() - 4) + suffix);
      return it == song.camera_overrides.end() ? Text{} : Text(it->second);
    };
    auto cast = song.cast.find(Integer(field("id")));
    if (field("org_name") == base && cast != song.cast.end() &&
        field("chara") == cast->second &&
        file.entries.contains(Upper(value) + ".A3DA")) {
      main = Upper(value);
      break;
    }
  }
  for (auto& [name, entry] : file.entries) {
    if (!name.ends_with(".A3DA"))
      continue;
    auto label = name.substr(0, name.size() - 5);
    int id = label == main ? 1
             : label.starts_with(stem + "_PARTS")
                 ? Integer(Text(label).substr(stem.size() + 6))
                 : -1;
    if (id < 0)
      continue;
    try {
      result[id].Load(file.Read(name));
    } catch (const std::invalid_argument&) {
      result.erase(id);
    }
  }
  return result;
}

struct Transition {
  double time{};
  double origin = -std::numeric_limits<double>::infinity();
  int frames{};
  bool active{};
  Focus from{}, to{};

  /// 负时长只写起值，零时长立即写终值。原版 2685D0 的步长单位为帧。
  Focus Interpolate(const Focus& start, float elapsed) const {
    if (!frames || (frames > 0 && elapsed >= frames))
      return to;
    if (frames < 0)
      return start;
    Focus out;
    for (int i = 0; i < 4; ++i)
      out[i] = std::lerp(start[i], to[i], elapsed / frames);
    return out;
  }

  // 直接定位用名义 60 Hz。终点仍有一次写入，下一拍才完全交还镜头轨。
  bool Covers(double seconds) const {
    return (seconds - origin) * 60. <= std::max(0, frames) + 1e-6;
  }

  Focus At(double seconds) const {
    return Interpolate(from, float((seconds - origin) * 60.));
  }
};

struct Shot {
  double time{}, origin{};
  std::size_t
      first_light_field{};  // 当前舞台首次生效的 CHANGE_FIELD 序号，从 1 开始。
  LightingSet settings;
  std::array<std::size_t, 2> light_revision{};
  const Optics* clip{};
};

struct LightPreset {
  std::optional<RGB> ambient, diffuse, specular, position;
};

// 原版 NPR1 + SSS 的 PS CB4 未开启逐曲灯光覆盖，前七行使用独立参数。
// 第八行 w 和后续填充在抓帧间不稳定，保留有效默认值，避免把未初始化字节传给着色器。
constexpr std::array<RGBA, 9> kScatterNpr{{{1, 1, 1, 1},
                                           {0, .18f, .3f, .3f},
                                           {1, .2f, .7f, .575f},
                                           {1, .05f, .1f, .3f},
                                           {0, .35f, 0, .2f},
                                           {1, 1, 1, 0},
                                           {1, .6f, 1, .7f},
                                           {1, 1, 1, 1},
                                           {0, 1, 1, 1}}};

// ADP 使用脚本时钟。按时间戳保存独立快照，避免跳转、回退或切换分支时沿用旧状态。
struct AdditionalLight {
  double time{};
  bool enabled{};  // 槽 0 是低字节开关，不是单精度浮点值。
  unsigned meter_event{};
  std::array<float, 85> values{};

  AdditionalLight() {
    for (int i : {1, 2, 3, 4, 6, 7, 8, 10, 11, 12})
      values[i] = -.1f;
    for (int i : {13, 15, 16, 17, 21, 32, 37, 39, 41, 44, 45, 46, 57, 60, 62,
                  72, 79, 80})
      values[i] = 1;
    values[14] = values[22] = values[43] = .2f;
    values[18] = values[19] = values[20] = values[35] = .3f;
    values[33] = .05f;
    values[34] = .1f;
    values[38] = .575f;
    values[61] = .6f;
    values[63] = .7f;
    values[64] = .875f;
  }

  // 槽 1 非负时手动曝光，槽 46 始终作倍率。零倍率承载演出黑场，灯光分组不改变这条轨道。
  void ApplyExposure(RenderParams& p) const {
    p.meter_event = meter_event;
    if (values[1] >= 0) {
      p.exposure = values[1];
      p.auto_exposure = false;
    }
    p.exposure *= values[46];
  }

  // nonsss 由 ADP 改写角色光颜色和 NPR 参数，主光方向与 SSS 共用舞台和 DSC 的求值结果。
  void ApplyLighting(RenderParams& p, float brightness) const {
    const auto& v = values;
    auto color = [&](int slot, RGB& dst) {
      if (v[slot] < 0)
        return;
      for (int i = 0; i < 3; ++i)
        dst[i] = v[slot + i] < 0 ? v[slot] : v[slot + i];
    };
    p.additional_light = true;
    color(2, p.character.ambient);
    color(6, p.character.diffuse);
    color(10, p.character.specular);
    p.npr = {{{v[39], v[15] * brightness, v[16], v[17]},
              {v[18], v[14], v[19], v[20]},
              {v[21], v[22], v[37], v[38]},
              {v[32], v[33], v[34], v[35]},
              {v[40], v[41], v[42], v[43]},
              {v[44], v[45], v[57], v[59]},
              {v[60], v[61], std::max(.0001f, v[62]), std::min(.9999f, v[63])},
              {1, v[72], v[80], v[62]},
              {0, 1, 1, 1}}};
  }
};

// 表头给出记录数、数据区字节数和偏移。30/60 Hz 时间基按每条记录自带的秒数判定。
std::vector<AdditionalLight> ReadAdditional(const fs::path& file, int branch) {
  std::error_code ec;
  if (!AssetIsFile(file, ec))
    return {};
  auto bytes = AssetSize(file, ec);
  constexpr std::uint64_t kMaxProperties = 64 * 1024;
  if (ec || bytes < 24 || bytes > 24 + kMaxProperties + 32 * 65536)
    return {};
  AssetInput in(file, std::ios::binary);
  auto read = [&](auto& words) {
    if (!in.read(reinterpret_cast<char*>(words.data()), sizeof(words)))
      return false;
    if constexpr (std::endian::native == std::endian::big) {
      for (auto& word : words) {
        auto data = reinterpret_cast<unsigned char*>(&word);
        std::reverse(data, data + sizeof(word));
      }
    }
    return true;
  };
  std::array<std::uint64_t, 3> header{};
  // 导出工具可在 24 字节表头后插入 JSON 属性区。偏移以文件开头为准，
  // 不要求 32 字节对齐。保留对条目总长及文件尾的严格检查。
  if (!read(header) || header[0] > 65536 || header[2] < 24 ||
      header[2] > 24 + kMaxProperties || header[2] > bytes ||
      header[1] != bytes - header[2] || header[1] != header[0] * 32)
    return {};
  if (header[2] != 24) {
    std::string metadata(header[2] - 24, '\0');
    if (!in.read(metadata.data(), metadata.size()) || metadata.front() != '{' ||
        metadata.back() != '}')
      return {};
  }
  std::vector<AdditionalLight> result;
  AdditionalLight snapshot;
  std::array<bool, 85> specific{};
  float previous = -std::numeric_limits<float>::infinity(), due = previous;
  for (std::uint64_t i = 0; i < header[0]; ++i) {
    std::array<std::uint32_t, 8> w;
    if (!read(w))
      return {};
    float seconds = std::bit_cast<float>(w[0]);
    float frame = float(w[2] | (std::uint64_t(w[3]) << 32));
    auto mode = w[4], slot = w[5];
    if (!std::isfinite(seconds) || seconds < previous ||
        slot >= specific.size())
      return {};
    previous = seconds;
    float t = frame * (1.f / 30.f);
    if (std::abs(seconds - t) > .002f)
      t = frame * (1.f / 60.f);
    due = std::max(due, t - .0001f);
    // 每个分支第一次写入时只覆盖当前槽位。
    if (mode ? mode != std::uint32_t(branch) : specific[slot])
      continue;
    if (mode)
      specific[slot] = true;
    if (slot == 0) {
      snapshot.enabled = (w[6] & 0xff) != 0;
    } else if (slot == 84) {
      // 6186A0 只消费低字节。其余字节可能是上一条浮点值的残留。
      // 保留记录序号，便于跨步查询和倒退定位，不把脉冲当作常开参数。
      snapshot.meter_event = (w[6] & 0xff) ? static_cast<unsigned>(i + 1) : 0;
    } else {
      if (!(slot <= 22 || (slot >= 32 && slot <= 35) ||
            (slot >= 37 && slot <= 46) || slot == 57 ||
            (slot >= 59 && slot <= 64) || slot == 72 || slot == 79 ||
            slot == 80))
        continue;
      float x = std::bit_cast<float>(w[6]);
      if (!std::isfinite(x) || std::abs(x) > 128 || (slot == 46 && x < 0))
        return {};
      snapshot.values[slot] = x;
    }
    snapshot.time = due;
    if (!result.empty() && result.back().time == due)
      result.back() = snapshot;
    else
      result.push_back(snapshot);
  }
  return result;
}

std::string LightCategory(const std::string& name) {
  // 旧表可按舞台前缀定位归档，成员名仍须完全匹配。
  auto key = Upper(name);
  if (!key.starts_with("STG") || key.size() < 6)
    return {};
  std::size_t at = 3;
  if (key[at] == 'D') {
    at = key.find_first_not_of("0123456789", at + 1);
    if (at == std::string::npos || at == 4)
      return {};
  }
  if (key.compare(at, 2, "PV") && key.compare(at, 2, "NS"))
    return {};
  auto end = key.find_first_not_of("0123456789", at + 2);
  if (end == at + 2 || at + 2 == key.size())
    return {};
  return "EFF" + key.substr(0, end);
}

template <class T>
struct Preset {
  double time;
  T values;
};

// 定位时按谱面 60 Hz 重建缓存。新指令在任务更新前提交，恰好在末拍
// 中断时旧目标还没有入缓存。实播则由主视口记录实际完成的预设。
template <class Keys>
std::size_t PreviousPreset(const Keys& keys, double seconds) {
  if (keys.empty())
    return 0;
  const auto& last = keys.back();
  const double frames = (seconds - last.time) * 60.;
  return frames > std::max(0, last.values.transition) + 1e-6 ? keys.size()
                                                            : last.source;
}

constexpr RenderParams::BloomPreset kDefaultBloom{};
constexpr RenderParams::ColorPreset kDefaultColor{
    1, 1, 1, 1, {1, 1, 1}, 1, 0, 0};

struct BloomKey {
  double time;
  RenderParams::BloomPreset values;
  std::size_t source;
};

// 0x268940 将 Gamma 与 Contrast 的和换算为每通道的输入区间，再由 0x4A06E0 求逆。
// 颜色预设来自 cc.txt，和最终色调映射使用的全局 gamma 是两组独立参数。
struct ColorKey {
  double time;
  RenderParams::ColorPreset values;
  std::size_t source;
  RGB scale{1, 1, 1}, offset{};

  // 预计算逐色变换，避免每帧重复求幂。异常的退化区间按 TONE_TRANS 规则整体复位。
  ColorKey(const RenderParams::ColorPreset& row, std::size_t previous)
      : time(row.start), values(row), source(previous) {
    for (int i = 0; i < 3; ++i) {
      float g = row.gamma[i] + row.contrast;
      if (std::abs(g - 2.f) <= 1.e-6f)
        continue;
      float exponent = .5f * std::max(g, .125f);
      float low = g < 2.f ? std::pow(.075f, exponent) : 0.f;
      float high = g > 2.f ? std::pow(.95f, exponent) : 1.f;
      if (high - low < .0001f) {
        scale = {1, 1, 1};
        offset = {};
        return;
      }
      scale[i] = 1.f / (high - low);
      offset[i] = -low * scale[i];
    }
  }

  // 2686F0 先混合六个表值，再走 268940 的非线性转换。色相和亮度不参与。
  ColorKey Blend(const RenderParams::ColorPreset& from, float weight) const {
    auto row = values;
    row.saturation = std::lerp(from.saturation, row.saturation, weight);
    row.exposure = std::lerp(from.exposure, row.exposure, weight);
    row.contrast = std::lerp(from.contrast, row.contrast, weight);
    for (int i = 0; i < 3; ++i)
      row.gamma[i] = std::lerp(from.gamma[i], row.gamma[i], weight);
    return ColorKey(row, source);
  }
};

// 舞台和 A3DA 提供槽 0，DSC 52 或 55 选择槽 1。即使强度为零，脚本仍然持有控制权。
// 原版 0x4A44C5–0x4A4547 在上传前剔除极弱强度，仅对乘色和加色执行一次预乘。
void ApplyFade(RenderParams& p, const DscVisual& visual, double seconds) {
  if (visual.fade) {
    p.fade_color = visual.fade->Sample(seconds);
    p.fade_mode = visual.fade->mode;
  }
  float& alpha = p.fade_color[3];
  if (alpha <= .01f)
    alpha = 0.f;
  else if (p.fade_mode == 1 || p.fade_mode == 2)
    for (int i = 0; i < 3; ++i)
      p.fade_color[i] *= alpha;
}

}  // namespace

// 每张谱面对应一套渲染参数轨道。构建完成后只读，场次引用的灯光曲线由 clips 持有。
struct RenderParamTrack::Data {
  const ChartTimeline& timeline;
  DscRenderTrack render_state;
  std::map<std::string, LightingSet> stages;
  std::map<std::string, Optics> clips;
  std::map<int, CameraOptics> shots;
  std::map<int, LightPreset> lights;
  std::vector<AdditionalLight> additional;
  float brightness;
  std::vector<Shot> fields;
  std::vector<Transition> focus;
  std::vector<BloomKey> bloom;
  std::vector<ColorKey> colors;
  std::vector<Preset<std::size_t>> tone_writes, saturation_writes;
  std::vector<Preset<float>> shadow_range;

  // 先建独立的预设和归档索引，再将镜头与场次绑定到时间轴。
  Data(const Rom& rom, const Song& song, const ChartTimeline& tl)
      : timeline(tl), render_state(song, tl), shots(Cameras(rom, song)) {
    brightness = song.npr_lightness >= 0.f ? song.npr_lightness : 1.f;
    additional = ReadAdditional(
        rom.root / "add_param" / ("pv_" + Id3(song.id) + ".adp"), tl.branch);
    auto pv = "pv" + Id3(song.id);
    auto directory = rom.root / "pv_param" / pv;
    LoadFocus(directory);
    LoadPresets(directory);
    LoadStageTables(rom, song);
    BuildShots(rom, song, pv);
  }

  // 被新景深指令打断时，使用当前过渡曲线在该帧的值作为下一段起点。
  void LoadFocus(const fs::path& directory) {
    std::map<int, Focus> table;
    Rows(
        ReadText(directory / "dof.txt"),
        [&](auto& w) {
          if (int id = Integer(w[0]); id >= 0)
            table.try_emplace(id, Focus{Number(w[1]), Number(w[2]),
                                        Number(w[3]), Number(w[4])});
        },
        true);
    Transition current;
    for (const auto& cue : timeline.dof) {
      current.time = cue.time;
      current.active = cue.enabled;
      if (!cue.enabled) {
        // 49F740 只关开关，不清上次四个数值，也不取消 2685D0 仍在推进的过渡。
        focus.push_back(current);
        continue;
      }
      const auto it = table.find(cue.id);
      if (cue.time != current.origin) {
        current.from = current.At(cue.time);
        // 连续播放使用已提交的上一拍。定位没有该历史，用前一名义帧的镜头补起值。
        const double previous = cue.time - 1. / 60.;
        if (focus.empty() || !current.Covers(previous)) {
          if (auto lens = CameraFocus(previous))
            current.from = lens->value;
        }
      }
      current.origin = cue.time;
      current.frames = cue.frames;
      current.to = it == table.end() ? kDefaultFocus : it->second;
      focus.push_back(current);
    }
  }

  // 表中预设按原始 ID 保存，只将当前分支引用的曝光、辉光和阴影变化写入时间轴。
  void LoadPresets(const fs::path& directory) {
    Rows(
        ReadText(directory / "chara_light.txt"),
        [&](auto& w) {
          auto optional = [&](int index) -> std::optional<RGB> {
            try {
              return Triple(w, index);
            } catch (const std::invalid_argument&) {
              return {};
            }
          };
          if (int id = Integer(w[17]); id >= 0)
            lights[id] = {optional(1), optional(4), optional(7), optional(11)};
        },
        true);
    std::map<int, RenderParams::BloomPreset> bp;
    std::map<int, RenderParams::ColorPreset> cp;
    Rows(
        ReadText(directory / "bloom.txt"),
        [&](auto& w) {
          if (int id = Integer(w[0]); id >= 0 && !bp.contains(id))
            bp[id] = {Triple(w), Triple(w, 4), Number(w[7]), 0, 0};
        },
        true);
    Rows(
        ReadText(directory / "cc.txt"),
        [&](auto& w) {
          if (int id = Integer(w[0]); id >= 0 && !cp.contains(id))
            cp[id] = {Number(w[1]),
                      Number(w[2]),
                      Number(w[3]),
                      Number(w[4]),
                      Triple(w, 5),
                      Number(w[8]),
                      0,
                      0};
        },
        true);
    for (std::size_t i = 0; i < timeline.script.commands.size(); ++i) {
      const auto& c = timeline.script.commands[i];
      if (c.op != 53 && c.op != 54 && c.op != 86 && c.op != 93 && c.op != 94)
        continue;
      if (!timeline.routed[i])
        continue;
      auto a = timeline.script.Args(c);
      double t = timeline.script.AudioTime(c, timeline.branch);
      // 53、54 分别重写对应槽，但不会停掉 94 仍在运行的控制器。
      if (!colors.empty()) {
        if (c.op == 53)
          tone_writes.push_back({t, colors.size()});
        if (c.op == 54)
          saturation_writes.push_back({t, colors.size()});
      }
      if (c.op == 86)
        shadow_range.push_back({t, a[0] * .001f});
      if (c.op == 93) {
        // 0x269A80 查找失败返回 0xDAD89C，全零记录不会继承上次的辉光。
        auto b = bp.contains(a[0]) ? bp.at(a[0]) : kDefaultBloom;
        b.transition = a[1];
        b.start = t;
        bloom.push_back({t, b, PreviousPreset(bloom, t)});
      }
      if (c.op == 94) {
        // 0x269A50 的默认记录 0xDAD878 为八个 1，Gamma + Contrast 正好为 2。
        auto color = cp.contains(a[1]) ? cp.at(a[1]) : kDefaultColor;
        color.transition = a[2];
        color.start = t;
        colors.emplace_back(color, PreviousPreset(colors, t));
      }
    }
  }

  // 换分支须重置时钟。旧分支的游标越界时也按直接定位处理。
  bool InRange(const PostProcessClock& clock) const {
    return clock.next_ <= focus.size() && clock.bloom_.next <= bloom.size() &&
           clock.color_.next <= colors.size();
  }

  // 2686F0、2689F0 先取样再推进。中断不会存下半途的画面，严格越过终点
  // 才缓存目标。负时长最终缓存新记录，但当前画面保留旧值。
  using Step = PostProcessClock::PresetStep;
  template <class Keys>
  static void AdvancePreset(const Keys& keys, Step& state, double t, float step,
                            bool seek) {
    if (keys.empty())
      return;
    if (seek) {
      state.next = After(keys, t) - keys.begin();
      if (!state.next)
        return;
      const auto& key = keys[state.next - 1];
      state.source = key.source;
      state.progress = float((t - key.time) * 60.);
    } else if (state.next < keys.size() && keys[state.next].time <= t) {
      if (state.progress < 0.f)
        state.source = state.next;
      // 同一次派发中的多个目标在任务更新前反复替换，只有最后一个能写入。
      do {
        ++state.next;
      } while (state.next < keys.size() && keys[state.next].time <= t);
      state.progress = 0.f;
    }
    if (state.progress < 0.f)
      return;
    const auto& key = keys[state.next - 1];
    const int length = key.values.transition;
    state.weight = length > 0 ? std::min(1.f, state.progress / length)
                              : float(length == 0);
    state.written =
        seek ? std::min(t, key.time + std::max(0, length) / 60.) : t;
    state.progress += step;
    if (state.progress > length)
      state.progress = -1.f;
  }

  // 曝光和辉光强度与 A3DA 共用目标。保留当前场次显式动画，切场后只延续
  // 仍有新写入的过渡。饱和度及逐色变换使用独立槽 1。
  void ApplyPresets(RenderParams& p, double t, const Shot* shot,
                    const PostProcessClock* clock) const {
    const auto* clip = shot ? shot->clip : nullptr;
    if (auto k = After(shadow_range, t); k != shadow_range.begin())
      p.shadow_range = k[-1].values;
    if (bloom.empty() && colors.empty())
      return;
    Step b, c;
    if (clock) {
      b = clock->bloom_;
      c = clock->color_;
    } else {
      AdvancePreset(colors, c, t, 1.f, true);
      AdvancePreset(bloom, b, t, 1.f, true);
    }
    if (b.next) {
      const auto& key = bloom[b.next - 1];
      p.bloom_preset = key.values;
      if (!shot || b.written >= shot->time) {
        const auto& from =
            b.source ? bloom[b.source - 1].values : kDefaultBloom;
        for (int i = 0; i < 3; ++i)
          if (!clip || !clip->intensity[i].present)
            p.bloom_intensity[i] =
                std::lerp(from.color[i], key.values.color[i], b.weight);
      }
    }
    if (c.next) {
      const auto& key = colors[c.next - 1];
      p.color_preset = key.values;
      const auto& from = c.source ? colors[c.source - 1].values : kDefaultColor;
      const auto sample = c.weight == 1.f ? key : key.Blend(from, c.weight);
      if ((!shot || c.written >= shot->time) && !p.authored_exposure)
        p.exposure = sample.values.exposure * 2.f;
      // 对瞬时预设保留原脚本的同拍写入顺序，过渡中的下一次更新会重写槽。
      auto applies = [&](const auto& writes) {
        auto it = After(writes, t);
        return it == writes.begin() || it[-1].values != c.next ||
               (key.values.transition > 0 && it[-1].time <= c.written);
      };
      if (applies(saturation_writes))
        p.saturation = sample.values.saturation;
      if (applies(tone_writes)) {
        p.tone_scale = sample.scale;
        p.tone_offset = sample.offset;
      }
    }
  }

  // 读取静态舞台参数和可选灯光归档。目录或成员缺失时保留基础参数。
  void LoadStageTables(const Rom& rom, const Song& song) {
    Probes probes{rom, {}, {}};
    for (auto& [field, name] : song.fields) {
      auto stage = Upper(name);
      if (!stages.contains(stage))
        stages[stage] = StageBase(probes, stage);
    }
    if (std::any_of(
            timeline.fields.begin(), timeline.fields.end(),
            [&](const auto& cue) { return song.SpriteBackdrop(cue.index); }))
      stages.emplace(kSpriteEnvironment, StageBase(probes, kSpriteEnvironment));
    std::map<std::string, Clips> files;
    for (auto& [id, key] : song.stage_lighting) {
      if (clips.contains(key))
        continue;
      auto entry = rom.Auth(key);
      auto category = entry ? entry->category : LightCategory(key);
      if (category.empty())
        continue;
      try {
        auto path = rom.Local("auth_3d/" + category + ".farc");
        auto& file = files.try_emplace(category, path).first->second;
        auto text = file.Read((entry ? entry->name : key) + ".a3da");
        if (!text.empty())
          clips[key].Load(text);
      } catch (const std::invalid_argument&) {
        clips.erase(key);
      } catch (const std::runtime_error&) {
      }
    }
  }

  // 按场次继承最近的有效舞台，依次应用普通预设、卡通预设和 A3DA 灯光时钟。
  void BuildShots(const Rom& rom, const Song& song, const std::string& pv) {
    auto normal = ReadCuts(rom, pv, false), npr = ReadCuts(rom, pv, true);
    const Cut empty;
    auto cut_for = [&](const auto& cuts, int field) -> const Cut& {
      auto it = cuts.find(field);
      return it == cuts.end() ? empty : it->second;
    };
    auto stage_for = [&](int field) {
      if (song.SpriteBackdrop(field))
        return stages.find(kSpriteEnvironment);
      auto it = song.fields.find(field);
      return it == song.fields.end() ? stages.end()
                                     : stages.find(Upper(it->second));
    };
    auto current = stages.end();
    for (auto cue : timeline.fields) {
      current = stage_for(cue.index);
      if (current != stages.end())
        break;
    }
    const Optics* previous = nullptr;
    double origin = 0;
    std::map<const Optics*, double> started;
    StageLighting lighting;
    for (const auto& cue : timeline.fields) {
      const double t = cue.time;
      const int index = cue.index;
      Shot field;
      field.time = t;
      // 场次右端不显示。先保存上一片段结束前的雾参数，再让 Enter 处理舞台切换。
      // 不传播逐场 TXT 覆盖。静态预计算使直接定位与反向采样都不依赖渲染历史。
      if (!fields.empty()) {
        const auto& prior = fields.back();
        if (prior.clip && prior.time < t) {
          double frame =
              std::max(0., std::round((t - prior.origin) * 60.) - 1.);
          if (prior.clip->size > 0.)
            frame = std::min(frame, std::max(0., prior.clip->size - 1.));
          for (auto& slot : lighting.active.slots)
            prior.clip->SampleFog(slot, frame);
        }
      }
      if (auto next = stage_for(index); next != stages.end())
        current = next;
      if (current != stages.end())
        lighting.Enter(current->second, fields.size() + 1);
      field.first_light_field = lighting.first_field;
      // 换舞台或实际载入 LIGHT 才会替换共用颜色灯。精灵背景换图不会重新配灯。
      if (!fields.empty())
        field.light_revision = fields.back().light_revision;
      if (fields.empty() ||
          fields.back().first_light_field != lighting.first_field ||
          !cut_for(normal, index).direct.empty())
        field.light_revision.fill(fields.size() + 1);
      if (!cut_for(npr, index).direct.empty())
        field.light_revision[1] = fields.size() + 1;
      field.settings =
          lighting.TakeSnapshot(cut_for(normal, index), cut_for(npr, index));
      auto name = song.stage_lighting.find(index);
      if (name != song.stage_lighting.end() && clips.contains(name->second)) {
        auto clip = field.clip = &clips.at(name->second);
        auto offset = song.stage_light_frames.find(index);
        if (offset != song.stage_light_frames.end() && offset->second >= 0)
          origin = started[clip] = t - offset->second / 60.;
        else if (offset != song.stage_light_frames.end() &&
                 offset->second == -1 && started.contains(clip))
          origin = started.at(clip);
        else if (previous != clip) {
          // 续播片段的起点可能使用 DSC 绝对帧号，采样原点统一为音频时钟。
          double elapsed = (t + timeline.music_start) * 60 - clip->begin;
          if (clip->begin > 0 && elapsed >= 0 && elapsed < clip->size &&
              started.contains(clip) &&
              std::abs((started.at(clip) + timeline.music_start) * 60 -
                       clip->begin) < 1.1)
            origin = started.at(clip);
          else
            origin = started[clip] = t;
        }
        field.origin = origin;
      }
      previous = field.clip;
      fields.push_back(field);
    }
  }

  // 光照从舞台探针开始，显式灯光预设和 DSC 位置优先。零长度方向不覆盖现有光源。
  void ApplyVisual(RenderParams& p, double t, const Shot* shot) const {
    auto visual = timeline.VisualAt(t, shot ? shot->first_light_field : 0);
    ApplyFade(p, visual, t);
    auto vec = [](DscVector v) -> RGB { return {v.x, v.y, v.z}; };
    if (visual.tone) {
      p.tone_offset = vec(visual.tone->offset);
      p.tone_scale = vec(visual.tone->scale);
    }
    if (visual.saturation)
      p.saturation = *visual.saturation;
    // 4A42AA、4A4588 分别限制 PSE 的两个倍率。X 还用于构造 YCC 查表坐标。
    if (visual.pse) {
      p.pse_exposure_scale = std::clamp((*visual.pse)[0], .1f, 1.f);
      p.gamma *= std::clamp((*visual.pse)[1], .1f, 1.f);
    }
    auto apply = [&](ActorLight& light, int slot, std::optional<int> id,
                     std::optional<DscVector> position) {
      // 静态舞台方向已在读入 TXT 时选定，此处只补角色探针方向。
      if (slot == 0 && p.stage_probe && !light.animated)
        light.direction = Unit(p.probe->directions[slot], light.direction);
      std::optional<RGB> pos;
      if (id)
        if (auto it = lights.find(*id); it != lights.end()) {
          auto& preset = it->second;
          if (preset.ambient)
            light.ambient = *preset.ambient;
          if (preset.diffuse)
            light.diffuse = *preset.diffuse;
          if (preset.specular)
            light.specular = *preset.specular;
          pos = preset.position;
        }
      if (position)
        pos = vec(*position);
      if (pos) {
        auto direction = Unit(*pos, {});
        if (direction != RGB{}) {
          light.direction = direction;
          light.loaded = light.animated = true;
        }
      }
    };
    apply(p.character, 0, visual.chara, visual.chara_position);
    apply(p.stage, 1, visual.stage, visual.stage_position);
  }

  // 2E088F 每拍更新活动镜头。没有 DOF 轨的镜头只写曝光和饱和度。
  // 实播主视口已计算过景深时，其他通道仍需要应用镜头的辅助参数。
  std::optional<FocusState> CameraFocus(double t,
                                        RenderParams* params = nullptr,
                                        bool read_focus = true) const {
    auto cue = After(timeline.cameras, t);
    double sample = t;
    while (cue != timeline.cameras.begin()) {
      --cue;
      if (timeline.UsesEdit(t, &*cue))
        break;
      if (auto it = shots.find(cue->index); it != shots.end()) {
        const auto& lens = it->second;
        const auto [frame, cut] = CameraTime(timeline, *cue, sample);
        if (params)
          lens.auxiliary.Apply(*params, frame, cut);
        if (read_focus && lens.has_dof)
          return lens.Sample(frame, cut);
        break;
      }
      sample = cue->time;
    }
    return std::nullopt;
  }

  // 定位、历史取景和离线检查没有派发时钟。镜头写开关，过渡只覆盖数值。
  FocusState FocusAt(double t, std::optional<FocusState> lens) const {
    auto point = After(focus, t);
    if (point == focus.begin())
      return lens.value_or(FocusState{});
    const auto& key = point[-1];
    if (!lens)
      return {key.At(t), key.active};
    if (key.Covers(t))
      lens->value = key.At(t);
    return *lens;
  }
};

// 保存当前谱面参数快照，时间轴由演出会话持有。
RenderParamTrack::RenderParamTrack(const Rom& rom, const Song& song,
                                   const ChartTimeline& tl)
    : data_(std::make_shared<Data>(rom, song, tl)) {
}

void RenderParamTrack::AdvancePost(PostProcessClock& clock, double seconds,
                                   float step) const {
  if (!data_ || !std::isfinite(seconds) || !std::isfinite(step) || step < 0.f)
    return;
  const auto& keys = data_->focus;
  if (keys.empty() && data_->colors.empty() && data_->bloom.empty())
    return;
  const bool seek = !clock.last_ || seconds < *clock.last_ ||
                    !data_->InRange(clock);
  if (!seek && clock.last_ == seconds)
    return;
  if (seek)
    clock.Reset();
  clock.last_ = seconds;
  Data::AdvancePreset(data_->colors, clock.color_, seconds, step, seek);
  Data::AdvancePreset(data_->bloom, clock.bloom_, seconds, step, seek);
  // 只有 95 需要历史镜头值。没有该指令时由 Sample 一次读取镜头及辅助轨。
  if (keys.empty())
    return;
  const auto lens = data_->CameraFocus(seconds);
  if (seek) {
    const auto state = data_->FocusAt(seconds, lens);
    clock.enabled_ = state.enabled;
    clock.value_ = state.value;
    clock.next_ = After(keys, seconds) - keys.begin();
    if (clock.next_ > 0) {
      const auto& key = keys[clock.next_ - 1];
      if (key.Covers(seconds)) {
        clock.from_ = key.from;
        clock.progress_ = float((seconds - key.origin) * 60.);
      }
    }
  } else {
    // 2690D0 从上次最终写入值开始。不能先采本拍镜头，也不能倒推前一个预设。
    while (clock.next_ < keys.size() && keys[clock.next_].time <= seconds) {
      const auto& key = keys[clock.next_++];
      clock.enabled_ = key.active;
      if (!key.active)
        continue;
      clock.from_ = clock.value_;
      clock.progress_ = 0.f;
    }
    if (lens) {
      clock.enabled_ = lens->enabled;
      clock.value_ = lens->value;
    }
  }
  if (clock.progress_ >= 0.f) {
    // 2685D0 在镜头之后写四个参数。结束时保持终值一拍，不覆盖镜头开关。
    const auto& current = keys[clock.next_ - 1];
    clock.value_ = current.Interpolate(clock.from_, clock.progress_);
    clock.progress_ += step;
    if (clock.progress_ > current.frames)
      clock.progress_ = -1.f;
  }
}

float RenderParamTrack::AetOpacity(double seconds, bool toon) const {
  // 6184F7 把 79 号槽交给 AET 管理器。按脚本时钟独立查表，
  // 不依赖首个 3D 批次是否已提交，回跳、切换画风时也无需播放上一场。
  if (!toon || !data_ || !std::isfinite(seconds))
    return 1.f;
  const auto& cues = data_->additional;
  auto next = After(cues, seconds + data_->timeline.music_start);
  if (next == cues.begin())
    return 1.f;
  return std::clamp(next[-1].values[79], 0.f, 1.f);
}

std::size_t RenderParamTrack::LightRevision(double seconds, bool toon) const {
  if (!data_ || !std::isfinite(seconds))
    return 0;
  auto next = After(data_->fields, seconds);
  return next == data_->fields.begin() ? 0 : next[-1].light_revision[toon];
}

bool RenderParamTrack::StageVisible(double seconds) const {
  return !data_ || !data_->render_state.Sample(seconds).stage_hidden;
}

// 每帧从场次基础值开始，依次应用镜头、脚本、角色补光和后处理，避免跳转时遗留上一帧参数。
RenderParams RenderParamTrack::Sample(std::string_view stage, double t,
                                      bool toon, bool scatter,
                                      bool alternate_lighting,
                                      const PostProcessClock* clock) const {
  // 43B3BF 查询全局画风和 b9。现有演奏抓帧的 b9 为零，ADP 仍按 MM 独立求值。
  RenderParams p;
  if (!data_ || !std::isfinite(t))
    return p;
  auto& d = *data_;
  auto field = After(d.fields, t);
  if (field != d.fields.begin()) {
    auto& shot = field[-1];
    p = shot.settings.Select(toon, alternate_lighting);
    if (shot.clip) {
      double f = std::max(0., 60 * (t - shot.origin));
      if (std::abs(f - std::round(f)) < .001)
        f = std::round(f);
      shot.clip->Sample(p, f);
    }
  } else if (auto it = d.stages.find(Upper(stage)); it != d.stages.end())
    p = it->second.Select(toon, alternate_lighting);
  else if (!d.fields.empty())
    p = d.fields.front().settings.Select(toon, alternate_lighting);

  p.script = d.render_state.Sample(t);
  p.character_lightness = d.brightness;
  // 纯背景场使用自己的环境光。只有三维舞台具有可绘制镜面。
  if (p.script.stage_hidden) {
    p.stage_row = -1;
    p.reflection = false;
  }
  const auto* active = field == d.fields.begin() ? nullptr : &field[-1];
  const bool playback = clock && clock->last_ == t && d.InRange(*clock);
  const bool live_focus = playback && !d.focus.empty();
  const auto lens = d.CameraFocus(t, &p, !live_focus);
  const auto state = live_focus ? FocusState{clock->value_, clock->enabled_}
                                : d.FocusAt(t, lens);
  const auto& focus = state.value;
  d.ApplyVisual(p, t, active);
  d.ApplyPresets(p, t, active, playback ? clock : nullptr);
  // 阴影与 IBL 都使用当前人物主光。静态舞台可由探针定向，LIGHT、A3DA 和本舞台 DSC 可显式改向。
  p.shadow_direction = p.character.direction;
  if (!p.probe)
    p.probe = IblProbe::Neutral();
  p.probe_rotation = p.probe->Rotation(p.character.direction);
  p.character_specular_base = p.character.specular;
  if (toon) {
    if (scatter)
      p.npr = kScatterNpr;
    p.npr[0][1] = d.brightness;
    auto key = After(d.additional, t + d.timeline.music_start);
    if (key != d.additional.begin() && key[-1].enabled) {
      key[-1].ApplyExposure(p);
      if (!scatter)
        key[-1].ApplyLighting(p, d.brightness);
    }
  }
  // 原版同一倍率作用于手动曝光和自动测光的基准值。必须在 ADP 手动覆盖后统一相乘。
  p.exposure = std::min(16.f, p.exposure * p.pse_exposure_scale);
  if (std::all_of(focus.begin(), focus.end(),
                  [](float v) { return std::isfinite(v); })) {
    p.dof_distance = focus[0];
    p.dof_range = focus[1];
    p.dof_fuzz = focus[2];
    // 4A5FC4 同时检查启用位和正强度。仅在提交时屏蔽禁用值。
    p.dof_ratio = state.enabled ? std::max(0.f, focus[3]) : 0.f;
  }
  return p;
}

}  // namespace anydiva
