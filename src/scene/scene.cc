#include "actors/props.h"
#include "app/load_cancel.h"
#include "resources/a3da.h"
#include "resources/asset_io.h"
#include "scene/monitor_binding.h"
#include "scene/stage_clock.h"

namespace anydiva {
using namespace a3da;

namespace {
// 一个 A3DA 镜头的局部眼点、兴趣点、父节点与独立镜头参数。
struct CameraClip {
  TransformTrack root;
  std::array<Curve, 3> eye, target;
  Curve fov, roll;
  float aspect{};
  int frames{};
  bool horizontal{};

  // 只收集首个 camera_root 的属性。play_control.size 为局部总帧数，含末帧。
  explicit CameraClip(Text data) {
    Props p;
    Lines(data, [&](Text key, Text value) {
      if (key.starts_with("camera_root.0."))
        p[key.substr(14)] = value;
      else if (key == "play_control.size")
        frames = Integer(value, 0);
    });
    aspect = Number(Get(p, "view_point.aspect"));
    horizontal = Get(p, "view_point.fov_is_horizontal") == "1";
    root.Read(p, "");
    for (int i = 0; i < 3; ++i) {
      auto axis = std::string("trans.") + "xyz"[i];
      eye[i] = Curve(p, "view_point." + axis);
      target[i] = Curve(p, "interest." + axis);
    }
    fov = Curve(p, "view_point.fov");
    roll = Curve(p, "view_point.roll");
  }
};

// 校验实际关键帧覆盖，不能依据常量通道、外推结果或同名编号猜测缺失的时长。
std::optional<CameraView> ContinueLastShot(const CameraTrack& track,
                                           const CameraClip& clip,
                                           const ChartTimeline& tl,
                                           const CameraCue& previous,
                                           const CameraCue& cue, double t) {
  const double last = double(clip.frames) - 1;
  const double split = (cue.time - previous.time) * 60;
  const double start = (previous.time + tl.music_start) * 60;
  if (last <= split || start < 0 || std::abs(start - std::round(start)) > .0011)
    return {};
  for (const auto& curves : {&clip.eye, &clip.target})
    for (const auto& c : *curves)
      if (c.keys.empty() || c.keys.front().frame != 0 ||
          c.keys.back().frame != last)
        return {};
  // BASE 使用整曲帧号。核对世界位置和滚转，保留原 PARTS 的视场角，避免在切镜处跳变。
  constexpr float pose_tolerance = .00003f;
  auto confirmed = [&](double f) -> std::optional<CameraView> {
    auto part = track.Sample(previous.index, f),
         base = track.Sample(1, std::round(start) + f);
    if (!part || !base || std::abs(part->roll - base->roll) > pose_tolerance)
      return {};
    for (int i = 0; i < 3; ++i)
      if (std::abs(part->eye[i] - base->eye[i]) > pose_tolerance ||
          std::abs(part->target[i] - base->target[i]) > pose_tolerance)
        return {};
    return part;
  };
  if (!confirmed(0) || !confirmed(split) || !confirmed(last))
    return {};
  return confirmed(std::min(last, CameraTime(tl, previous, t).first));
}
}  // namespace

// 已解析的镜头按编号保存，角色专属 BASE 按完整名称保存，避免与 PARTS 混用。
struct CameraTrack::Data {
  std::map<int, CameraClip> cameras;
  std::map<std::string, CameraClip> variants;
  const CameraClip*
      selected{};  // 借用 variants 中稳定的节点，所有成员读完后再选取。

  // 按原始文件名解析 BASE、角色变体和 PARTS 编号。可选片段损坏不影响其他镜头。
  void LoadClips(Clips& archive, const std::string& stem) {
    for (const auto& [file, slice] : archive.entries) {
      if (!file.ends_with(".A3DA"))
        continue;
      auto name = file.substr(0, file.size() - 5);
      int index = -1;
      bool variant = name.starts_with(stem + "_BASE_");
      if (name == stem + "_BASE")
        index = 1;
      if (name.starts_with(stem + "_PARTS"))
        index = Integer(Text(name).substr(stem.size() + 6));
      if (!variant && index < 0)
        continue;
      try {
        auto member = archive.Read(file);
        if (variant)
          variants.try_emplace(name, member);
        else
          cameras.try_emplace(index, member);
      } catch (const std::invalid_argument&) {
        // 当前条目无效，继续检查其余成员。
      }
    }
  }

  // 必须同时匹配被替换的 BASE、演出位置和角色，才使用变体。
  void SelectBase(const Song& song, const std::string& stem) {
    for (const auto& [key, name] : song.camera_overrides) {
      if (!key.ends_with(".name"))
        continue;
      auto prefix = key.substr(0, key.size() - 4);
      auto property = [&](const char* prop) -> Text {
        auto it = song.camera_overrides.find(prefix + prop);
        return it == song.camera_overrides.end() ? Text() : Text(it->second);
      };
      if (property("org_name") != stem + "_BASE")
        continue;
      auto cast = song.cast.find(Integer(property("id")));
      auto variant = variants.find(Upper(name));
      if (cast != song.cast.end() && cast->second == property("chara") &&
          variant != variants.end()) {
        selected = &variant->second;
        break;
      }
    }
  }
};

// 未指定演员表时，保留普通 BASE 镜头。
CameraTrack CameraTrack::Load(const fs::path& root, int id) {
  Song song;
  song.id = id;
  return Load(root, song);
}

// 镜头归档只在装载时访问，后续采样使用内存中的曲线。
CameraTrack CameraTrack::Load(const fs::path& root, const Song& song) {
  CameraTrack track;
  const auto stem = "CAMPV" + Id3(song.id);
  Clips archive(root / "auth_3d" / (stem + ".farc"));
  auto data = std::make_shared<Data>();
  data->LoadClips(archive, stem);
  data->SelectBase(song, stem);
  track.data_ = std::move(data);
  return track;
}

// 同一 BASE 的多个角色版本只计一个镜头编号。
std::size_t CameraTrack::size() const {
  return data_ ? data_->cameras.size() : 0;
}

// 先把眼点和兴趣点变换到世界坐标，再将水平视场角转换为渲染使用的垂直视场角。
std::optional<CameraView> CameraTrack::Sample(int index, double frame,
                                              double cut) const {
  if (!data_ || !std::isfinite(frame))
    return {};
  auto it = data_->cameras.find(index);
  if (it == data_->cameras.end())
    return {};
  auto& clip = index == 1 && data_->selected ? *data_->selected : it->second;
  CameraView view{};
  const auto root = clip.root.Transform(frame, cut);
  view.eye = CameraPoint(root, clip.eye, frame, cut);
  view.target = CameraPoint(root, clip.target, frame, cut);
  for (int i = 0; i < 3; ++i)
    if (!std::isfinite(view.eye[i]) || !std::isfinite(view.target[i]))
      return {};
  view.fov = clip.fov.At(frame, cut);
  view.roll = clip.roll.At(frame, cut);
  if (clip.horizontal && clip.aspect > 0)
    view.fov = float(2 * std::atan(std::tan(view.fov * .5) / clip.aspect));
  if (!(view.fov > 0 && view.fov < std::numbers::pi) ||
      !std::isfinite(view.roll))
    return {};
  return view;
}

// 按场次和切镜边界采样。已存在的片段若本帧无效，交给上层沿用前一镜头。
std::optional<CameraView> CameraTrack::Sample(const ChartTimeline& tl,
                                              const CameraCue& cue,
                                              double t) const {
  auto [frame, cut] = CameraTime(tl, cue, t);
  if (!data_ || data_->cameras.contains(cue.index))
    return Sample(cue.index, frame, cut);

  // PV214 的 PARTS92 缺失。只有末镜可继续使用未结束的前段，直接按编号查找仍报告缺项。
  if (tl.cameras.size() < 2 || !std::isfinite(t) || t < cue.time ||
      cue.frame != 0)
    return {};
  const auto& last = tl.cameras.back();
  if (last.offset != cue.offset || last.index != cue.index ||
      last.time != cue.time || tl.UsesEdit(t, &cue))
    return {};
  const auto& previous = tl.cameras[tl.cameras.size() - 2];
  auto source = data_->cameras.find(previous.index);
  if (source == data_->cameras.end() || previous.index <= 1 ||
      previous.frame != 0 || previous.time >= cue.time ||
      tl.UsesEdit(cue.time, &previous))
    return {};
  return ContinueLastShot(*this, source->second, tl, previous, cue, t);
}

namespace {
// 动画在歌曲中的生效区间为 [start, end)，origin 指向局部第零帧。
struct Run {
  double start, end, origin;
  bool loop, expired, from_dispatch;
};

// 同一材质纹理的图案序列和 UV 变换曲线。
struct TextureTrack {
  std::string name;
  int pattern = -1, offset{};
  std::array<Curve, 10> channels;

  std::array<float, 6> Transform(double frame) const {
    auto value = [&](int i) { return channels[i].At(frame); };
    auto scale = [&](int i) {
      float x = value(i);
      return std::abs(x) > 1.e-6f ? x : 1.f;
    };
    const float ru = scale(4), rv = scale(5), cu = scale(6), cv = scale(7);
    const float a = value(8) + value(9);
    const float c = std::cos(a), s = std::sin(a), u = ru / cu, v = rv / cv;
    // 以 (0.5,0.5) 为中心旋转，再按重复次数与覆盖率缩放，最后加偏移。
    return {c * u,
            -s * u,
            .5f * (1 - c + s) * u + (1 - ru) / cu + (value(2) - value(0)) * ru,
            s * v,
            c * v,
            .5f * (1 - c - s) * v + (1 - rv) / cv + (value(3) - value(1)) * rv};
  }
};

// 舞台节点在通用变换之外还绑定网格序列和材质轨道。
struct StageNode : Node {
  std::vector<TextureTrack> textures;
  bool discrete{};
  std::set<int> blendable;

  // 常驻布景也可有有限长度的贴图序列。贴图播完不代表网格应当撤下。
  bool AnimatedGeometry() const {
    auto keyed = [](const auto& channels) {
      return std::any_of(channels.begin(), channels.end(),
                         [](const Curve& c) { return c.keys.size() > 1; });
    };
    return shape >= 0 || visibility.keys.size() > 1 || keyed(translation) ||
           keyed(rotation) || keyed(scale);
  }

  void ReadTextures(const Props& p,
                    const std::unordered_map<Text, int>& curves) {
    static constexpr const char* kLabels[] = {
        "translateFrameU", "translateFrameV", "offsetU",   "offsetV",
        "repeatU",         "repeatV",         "coverageU", "coverageV",
        "rotateFrame",     "rotate"};
    for (auto& [key, value] : p) {
      if (value.empty() || !key.ends_with(".name") ||
          (!key.starts_with("tex_transform.") && !key.starts_with("tex_pat.")))
        continue;
      TextureTrack track;
      track.name = Upper(value);
      std::string prefix(key.substr(0, key.size() - 4));
      if (key.starts_with("tex_pat.")) {
        auto it = curves.find(Get(p, prefix + "pat"));
        if (it == curves.end())
          continue;
        track.pattern = it->second;
        track.offset = Integer(Get(p, prefix + "pat_offset"), 0);
      } else
        try {
          for (int i = 0; i < 10; ++i)
            track.channels[i] =
                Curve(p, prefix + kLabels[i], i >= 4 && i < 8 ? 1 : 0, true);
        } catch (const std::invalid_argument&) {
          continue;
        }
      textures.push_back(std::move(track));
    }
  }
};

// 目标批次上传后可能释放 CPU 顶点，需独立保留原始形变数据。
// 相邻模型拓扑匹配时才允许逐顶点形变，同帧多实例使用独立顶点覆盖。
struct Morphs {
  using Vertices = std::vector<SceneVertex>;
  using Override = std::shared_ptr<const Vertices>;

  struct Frame {
    std::map<std::pair<std::size_t, float>, Override> overrides;
    std::size_t bytes{};
  };

  std::map<std::size_t, std::vector<SceneVertex>> original;
  std::map<std::size_t, std::size_t> target;

  bool Link(StageScene& scene, const std::vector<std::size_t>& a,
            const std::vector<std::size_t>& b) {
    if (a.size() != b.size() || a == b)
      return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
      auto& x = scene.batches[a[i]];
      auto& y = scene.batches[b[i]];
      if (x.vertices.size() != y.vertices.size() || x.indices != y.indices ||
          (target.contains(a[i]) && target.at(a[i]) != b[i]))
        return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
      for (auto index : {a[i], b[i]}) {
        auto& vertices = scene.batches[index].vertices;
        if (original.try_emplace(index, vertices).second)
          scene.stream_bytes += vertices.size() * sizeof(SceneVertex);
      }
      target[a[i]] = b[i];
      scene.batches[a[i]].vertex_revision = 1;
    }
    return true;
  }

  void Interpolate(Vertices& vertices, std::size_t index, float t) const {
    auto& a = original.at(index);
    if (t == 0) {
      vertices = a;
      return;
    }
    auto& b = original.at(target.at(index));
    auto mix = [t](float x, float y) { return x + (y - x) * t; };
    for (std::size_t i = 0; i < a.size(); ++i) {
      const auto& p = a[i];
      const auto& q = b[i];
      auto& dst = vertices[i];
      dst.x = mix(p.x, q.x);
      dst.y = mix(p.y, q.y);
      dst.z = mix(p.z, q.z);
      dst.nx = mix(p.nx, q.nx);
      dst.ny = mix(p.ny, q.ny);
      dst.nz = mix(p.nz, q.nz);
      dst.u = mix(p.u, q.u);
      dst.v = mix(p.v, q.v);
      dst.u2 = mix(p.u2, q.u2);
      dst.v2 = mix(p.v2, q.v2);
      for (int k = 0; k < 4; ++k) {
        dst.tangent[k] =
            std::int16_t(std::round(mix(p.tangent[k], q.tangent[k])));
        dst.color[k] = mix(p.color[k], q.color[k]);
      }
    }
  }

  Override Sample(SceneBatch& batch, std::size_t index, float t,
                  Frame& frame) const {
    if (!batch.vertex_revision || batch.morph_weight == t)
      return {};
    if (batch.transforms.empty()) {
      batch.morph_weight = t;
      ++batch.vertex_revision;
      Interpolate(batch.vertices, index, t);
      return {};
    }
    // 首个实例复用动态顶点缓冲，其余实例权重相同时共享顶点覆盖。
    auto key = std::make_pair(index, t);
    if (auto it = frame.overrides.find(key); it != frame.overrides.end())
      return it->second;
    auto bytes = batch.vertices.size() * sizeof(SceneVertex);
    if (frame.bytes + bytes > (32u << 20))
      return {};
    frame.bytes += bytes;
    auto vertices = std::make_shared<Vertices>(batch.vertices.size());
    Interpolate(*vertices, index, t);
    return frame.overrides.emplace(key, std::move(vertices)).first->second;
  }
};

// 仅为带非单位主图矩阵的动态批次保留 ROM 默认值，按合并后的索引查找。
using MaterialUvs = std::unordered_map<std::size_t, std::array<float, 6>>;

// 一个 A3DA 文件对应一层，节点按父级优先排序，runs 记录可达的播放区间。
struct Layer {
  double fps = 60, size = 0;
  std::vector<StageNode> nodes;
  std::vector<Curve> shapes;
  std::map<int, int> modes;
  std::vector<Run> runs;
  StageLoop loop_clock;

  using BatchMap = std::map<std::string, std::vector<std::size_t>>;

  // 大型 A3DA 文本包含大量键。每 1024 行检查一次，避免取消时仍遍历整段动画。
  Layer(Text text, const std::atomic_bool* stop) {
    std::map<int, Props> objects, curves;
    std::size_t row = 0;
    Lines(text, [&](Text key, Text value) {
      if ((row++ & 1023) == 0)
        CheckLoadCancelled(stop);
      if (key == "play_control.fps") {
        float rate = Number(value);
        if (rate > 0 && rate <= 1000)
          fps = rate;
      } else if (key == "play_control.size") {
        size = Number(value);
      } else {
        bool obj = key.starts_with("object.");
        if (!obj && !key.starts_with("curve."))
          return;
        key.remove_prefix(obj ? 7 : 6);
        auto dot = key.find('.');
        if (dot == Text::npos)
          return;
        int index = Integer(key.substr(0, dot));
        if (index < 0 || index > 100000)
          return;
        key.remove_prefix(dot + 1);
        if (obj && key.starts_with("material."))
          return;
        (obj ? objects : curves)[index][key] = value;
      }
    });
    std::unordered_map<Text, int> shape_map;
    for (auto& [i, p] : curves) {
      CheckLoadCancelled(stop);
      auto name = Get(p, "name");
      if (name.empty())
        continue;
      try {
        shapes.emplace_back(p, "cv", 0, true);
        shape_map[name] = int(shapes.size() - 1);
      } catch (const std::invalid_argument&) {
      }
    }
    std::unordered_map<Text, const Props*> by_name;
    for (auto& [index, p] : objects)
      if (auto name = Get(p, "name"); !name.empty())
        by_name[name] = &p;
    std::unordered_map<const Props*, int> resolved;
    auto resolve = [&](auto& visit, const Props& p, int depth) -> int {
      CheckLoadCancelled(stop);
      if (depth > 128)
        return -1;
      if (auto it = resolved.find(&p); it != resolved.end())
        return it->second;
      resolved[&p] = -1;  // 先标记正在访问的节点，阻断父子循环。
      StageNode n;
      if (auto parent = Get(p, "parent_name"); !parent.empty()) {
        auto it = by_name.find(parent);
        if (it == by_name.end() ||
            (n.parent = visit(visit, *it->second, depth + 1)) < 0)
          return -1;
      }
      try {
        n.Read(p, "", true);
        n.visibility = Curve(p, "visibility", 1, true);
      } catch (const std::invalid_argument&) {
        return -1;
      }
      n.uid = Upper(Get(p, "uid_name"));
      n.ReadTextures(p, shape_map);
      bool morph = p.contains("morph");
      auto shape = shape_map.find(Get(p, morph ? "morph" : "pat"));
      if (shape != shape_map.end() && n.uid.size() >= 4) {
        n.discrete = !morph;
        n.shape = shape->second;
        n.offset = Integer(Get(p, morph ? "morph_offset" : "pat_offset"), 0);
      }
      nodes.push_back(std::move(n));
      return resolved[&p] = int(nodes.size() - 1);
    };
    for (auto& [index, p] : objects) {
      auto uid = Get(p, "uid_name");
      if (!uid.empty() && uid != "NULL")
        resolve(resolve, p, 0);
    }
  }

  // 合并外部物件后再绑定。同一 UID 可以挂在多个独立运动的父节点下。
  void Bind(const BatchMap& batches, std::vector<bool>& registered,
            StageScene& scene, Morphs& morphs) {
    for (auto& n : nodes) {
      auto it = batches.find(n.uid);
      if (it == batches.end())
        continue;
      n.batches = it->second;
      for (auto i : n.batches)
        registered[i] = true;
      if (n.shape < 0 || Integer(Text(n.uid).substr(n.uid.size() - 3)) < 0)
        continue;
      auto prefix = n.uid.substr(0, n.uid.size() - 3);
      for (auto t = batches.lower_bound(prefix);
           t != batches.end() && t->first.starts_with(prefix); ++t) {
        if (t->first.size() != n.uid.size())
          continue;
        int suffix = Integer(Text(t->first).substr(prefix.size()));
        if (suffix < 0)
          continue;
        n.shapes.emplace(suffix, t->second);
        for (auto i : t->second)
          registered[i] = true;
      }
      if (!n.discrete)
        for (auto& [suffix, source] : n.shapes) {
          auto next = n.shapes.find(suffix + 1);
          if (morphs.Link(scene, source,
                          next != n.shapes.end() ? next->second : n.batches))
            n.blendable.insert(suffix);
        }
    }
  }

  void Schedule(const ChartTimeline& timeline,
                const std::vector<bool>& active) {
    double origin = 0;
    double last_end = 0;
    bool started = false;
    bool expired = false;
    bool from_dispatch = false;
    const bool animated = std::any_of(
        nodes.begin(), nodes.end(),
        [](const StageNode& node) { return node.AnimatedGeometry(); });
    auto& fields = timeline.fields;
    for (std::size_t j = 0; j < fields.size(); ++j) {
      const double t = fields[j].time;
      const int field = fields[j].index;
      auto it = modes.find(field);
      if (it == modes.end())
        continue;
      int mode = it->second;
      if (mode >= -6 && mode <= -4)
        mode += 4;
      // 同刻的多条 CHANGE_FIELD 之间没有真正的离场间隔。
      const bool interrupted = started && last_end < t;
      const bool loop = mode == -3 || mode == -2;
      // 新增的循环句柄从零开始，连续保留的 -3/-2 不重新定位。
      // -1 明确用 DSC 原点重新追到当前时刻，不能沿用上一次起播的延迟。
      if (!started || mode >= 0 || (loop && interrupted)) {
        origin = t - std::max(0, mode) / 60.0;
        from_dispatch = mode == 0 || loop;
      } else if (mode == -1) {
        from_dispatch = false;
      }
      // 区间右端不参与绘制。若离场时尚未显示末帧，缺席期间播放结束，
      // -1 续播不能凭空补出末姿。离场前已经保持的末姿则允许恢复。
      if (mode != -1) {
        expired = false;
      } else if (interrupted && animated && size > 0 &&
                 StageFrameAt(last_end, origin) <= size - 1 &&
                 StageFrameAt(t, origin) >= size) {
        expired = true;
      }
      started = true;
      last_end = j + 1 < fields.size() ? fields[j + 1].time : kForever;
      // 失效区间也要保留，避免整张表为空时意外启用场景本地循环。
      if (last_end > t && active[j])
        runs.push_back({t, last_end, origin, loop, expired, from_dispatch});
    }
    // 仅在其他物件集中排程的主动画，在当前场景继续使用本地时钟。
    modes.clear();
  }

  void Sample(StageScene& scene, const StageTextures& textures,
              const MaterialUvs& defaults, const Morphs& morphs,
              Morphs::Frame& overrides, std::uint64_t generation, int field,
              double elapsed, double song_time,
              const StageClock* playback) const {
    double frame = elapsed * fps;
    bool loop = true;
    if (!runs.empty()) {
      auto it =
          std::upper_bound(runs.begin(), runs.end(), song_time,
                           [](double t, const Run& r) { return t < r.start; });
      if (it == runs.begin() || song_time >= (--it)->end || it->expired)
        return;
      const double origin = playback && it->from_dispatch
                                ? playback->Start(it->origin, song_time)
                                : it->origin;
      frame = StageFrameAt(song_time, origin);
      loop = it->loop;
      if (playback && loop && it->from_dispatch)
        if (auto sampled = loop_clock.Frame(*playback, it->origin, song_time))
          frame = *sampled;
    } else if (!modes.empty()) {
      auto it = modes.find(field);
      if (it == modes.end())
        return;
      frame = elapsed * 60 + std::max(0, it->second);
      loop = it->second == -2 || it->second == -3;
    }
    if (!std::isfinite(frame) || frame < 0)
      frame = 0;
    if (size > 0)
      frame = loop ? std::fmod(frame, size)
                   : std::min(frame, std::max(0., size - 1));
    std::vector<std::optional<SceneMatrix>> world(nodes.size());
    for (std::size_t i = 0; i < nodes.size(); ++i) {
      auto& node = nodes[i];
      if ((node.parent >= 0 && !world[node.parent]) ||
          node.visibility.At(frame) < .5f)
        continue;
      auto m = node.Transform(frame);
      if (node.parent >= 0)
        m = Compose(*world[node.parent], m);
      if (std::any_of(m.begin(), m.end(), [](float x) {
            return !std::isfinite(x) || std::abs(x) > 1.e18f;
          }))
        continue;
      world[i] = m;
      auto indices = &node.batches;
      float weight = 0;
      if (node.shape >= 0) {
        double t = frame + node.offset;
        if (size > 0 && t >= size)
          t -= size;
        float selected = shapes[node.shape].At(t);
        if (selected >= -.5f && selected < 1000) {
          int key = node.discrete ? int(std::round(selected)) : int(selected);
          auto it = node.shapes.find(key);
          if (it != node.shapes.end()) {
            if (node.blendable.contains(key))
              weight = std::max(0.f, selected - key);
            else if (!node.discrete && selected - key >= .5f)
              it = node.shapes.find(key + 1);
            if (it != node.shapes.end())
              indices = &it->second;
          }
        }
      }
      for (auto index : *indices) {
        auto& b = scene.batches[index];
        auto vertices = morphs.Sample(b, index, weight, overrides);
        b.transforms.push_back(m);
        const auto base_uv = defaults.find(index);
        if (!vertices && node.textures.empty() && base_uv == defaults.end()) {
          if (!b.surfaces.empty())
            b.surfaces.emplace_back();
          continue;
        }
        b.surfaces.resize(b.transforms.size());
        auto& surface = b.surfaces.back();
        surface.morph_vertices = std::move(vertices);
        // 每个实例从材质值出发。显式 tex_transform 整体覆盖，tex_pat 只换图。
        if (base_uv != defaults.end())
          surface.uv = base_uv->second;
        auto& mat = b.material;
        for (auto& track : node.textures) {
          auto matches = [&](int id) {
            return id >= 0 && scene.images[id].name == track.name;
          };
          bool base = matches(b.image), normal = matches(mat.normal_image);
          bool specular = matches(mat.specular_image),
               second = matches(mat.second_image);
          bool opacity = matches(mat.opacity_image);
          if (!(base || normal || specular || second || opacity))
            continue;
          if (track.pattern < 0) {
            auto uv = track.Transform(frame);
            if (!std::all_of(uv.begin(), uv.end(),
                             [](float x) { return std::isfinite(x); }))
              continue;
            if (base || normal || specular)
              surface.uv = uv;
            if (second || opacity)
              surface.second_uv = uv;
            continue;
          }
          double t = frame + track.offset;
          if (size > 0 && t >= size)
            t -= size;
          float f = shapes[track.pattern].At(t);
          if (!(f > -.5f && f < 999.5f))
            continue;
          int id = textures.Sample(scene, generation, track.name,
                                   int(std::round(f)));
          if (base)
            surface.image = id;
          if (normal)
            surface.normal_image = id;
          if (specular)
            surface.specular_image = id;
          if (second)
            surface.second_image = id;
          if (opacity)
            surface.opacity_image = id;
        }
      }
    }
  }
};
}  // namespace

// 场景的共享动画布局。动态实例和纹理的当前内容仍保存在各自的 StageScene 中。
struct StageScene::Layout {
  std::vector<Layer> layers;
  std::vector<std::size_t> moving;
  MaterialUvs defaults;
  StageTextures textures;
  Morphs morphs;

  // 按 UID 关联实例，识别静态、动态和反射专用批次。
  void Bind(StageScene& scene, const Layer::BatchMap& names, bool main);
};

namespace {
// 通过导出的反射代理名称识别专用镜面几何。
bool Reflection(Text key) {
  return key.find("_REFLECT") != Text::npos;
}

// 屏蔽由单独通道绘制的光晕代理以及当前未启用的镜面。
bool HiddenProxy(Text key, bool use_reflection) {
  return (!use_reflection && Reflection(key)) ||
         key.find("_LENSFLARE") != Text::npos ||
         key.find("_LENSGHOST") != Text::npos;
}

// 部分场次只借用其他物件集中的少量刚体。按源归档的图像下标重映射引用，
// 避免两个归档中相同的局部下标误指向同一张纹理。
void AddExternal(StageScene& scene, const Rom& rom, const fs::path& own_path,
                 const std::vector<Layer>& layers, Layer::BatchMap& names,
                 bool use_reflection, StageTextures& textures,
                 StageMeshLoader& loader) {
  std::map<std::string, std::set<std::string>> sources, prefixes;
  for (auto& layer : layers)
    for (auto& node : layer.nodes) {
      auto& uid = node.uid;
      if (uid.empty() || uid == "NULL" || names.contains(uid) ||
          HiddenProxy(uid, use_reflection))
        continue;
      auto set = rom.Owner(uid);
      if (!set || set->name == "DBG" || set->archive == own_path.filename())
        continue;
      sources[set->archive].insert(uid);
      if (node.shape >= 0)
        prefixes[set->archive].insert(uid.substr(0, uid.size() - 3));
    }
  if (sources.empty())
    return;
  auto mesh_bytes = [](const SceneBatch& b) {
    return b.vertices.size() * sizeof(SceneVertex) +
           b.indices.size() * sizeof(std::uint32_t);
  };
  std::size_t bytes = 0;
  for (auto& b : scene.batches)
    bytes += mesh_bytes(b);
  for (auto& image : scene.images)
    bytes += image.rgba.size() + image.source_mips.size();
  for (auto& [file, selected] : sources) {
    try {
      auto source = loader.Load(rom.Local("objset/" + file), &rom, &textures,
                                nullptr, &selected, &prefixes[file]);
      std::map<int, int> remap;
      std::size_t cost = 0;
      for (auto& batch : source.batches) {
        if (names.contains(Upper(batch.name)))
          continue;
        cost += mesh_bytes(batch);
        for (int id :
             {batch.image, batch.material.normal_image,
              batch.material.specular_image, batch.material.second_image,
              batch.material.opacity_image, batch.material.cube_image})
          if (id >= 0 && remap.try_emplace(id, -1).second)
            cost += source.images[id].rgba.size() +
                    source.images[id].source_mips.size();
      }
      if (bytes + cost > (512u << 20)) {
        scene.warnings.push_back(file + " exceeds stage memory budget");
        continue;
      }
      bytes += cost;
      for (auto& [old, index] : remap) {
        index = int(scene.images.size());
        scene.images.push_back(std::move(source.images[old]));
      }
      Layer::BatchMap added;
      for (auto& batch : source.batches) {
        auto uid = Upper(batch.name);
        if (names.contains(uid))
          continue;
        for (int* id :
             {&batch.image, &batch.material.normal_image,
              &batch.material.specular_image, &batch.material.second_image,
              &batch.material.opacity_image, &batch.material.cube_image})
          if (*id >= 0)
            *id = remap.at(*id);
        added[uid].push_back(scene.batches.size());
        scene.batches.push_back(std::move(batch));
      }
      names.merge(added);
    } catch (const std::runtime_error& e) {
      scene.warnings.push_back(file + " " + e.what());
    }
  }
}

// 读取本曲材质调整表显式指定的不透明材质名。
std::set<std::string> ForceOpaque(const Rom& rom, int pv) {
  std::set<std::string> result;
  auto folder = rom.Local("material_adjust_param/pv" + Id3(pv));
  std::error_code ec;
  if (!AssetIsDirectory(folder, ec))
    return result;
  for (const auto& file : AssetFiles(folder)) {
    if (Upper(file.extension().string()) != ".TXT" || !AssetIsFile(file, ec) ||
        AssetSize(file, ec) > 65536 || ec)
      continue;
    AssetInput in(file);
    for (std::string line; std::getline(in, line);) {
      auto start = line.find_first_not_of(" \t");
      if (start == line.npos)
        continue;
      auto end = line.find_first_of(" \t", start);
      if (end == line.npos ||
          Upper(Text(line).substr(start, end - start)) != "FORCE_OPAQUE")
        continue;
      auto value = line.find_first_not_of(" \t", end);
      if (value != line.npos && line[value] == '1' &&
          line.find_first_not_of(" \t\r", value + 1) == line.npos)
        result.insert(Upper(file.stem().string()));
    }
  }
  return result;
}

// 提取主根节点和播放控制的完整键值，缺少显隐关键帧时禁止猜测同步关系。
std::string Anchor(Text data) {
  if (data.find("object.1.uid_name=NULL") == Text::npos)
    return {};
  std::string result;
  Lines(data, [&](Text key, Text value) {
    if (!key.starts_with("object.1.") && !key.starts_with("play_control."))
      return;
    result.append(key).append("=").append(value).append("\n");
  });
  for (auto key : {"object.1.visibility.key.",
                   "play_control.begin=", "play_control.size="})
    if (result.find(key) == std::string::npos)
      return {};
  return result;
}

// 一次舞台加载的临时索引。entries 保持优先级顺序，fields 以动画 UID 和场次号索引播放模式。
// 仅在解析阶段持有归档和 ROM 引用，最终布局只保留采样所需数据。
struct StageSources {
  const Rom& rom;
  const Song& song;
  const ChartTimeline* timeline;
  const CastEffects& effects;
  std::vector<const AuthEntry*> entries;
  std::set<int> seen, active_fields;
  std::set<std::string> aliases, companions;
  std::vector<bool> active;
  std::map<int, std::map<int, int>> fields;
  std::map<std::string, Clips> archives;
  const AuthEntry* primary{};

  // 先收集舞台自身的主动画，再追加场次和角色动画，避免改变主布局判定。
  StageSources(const Rom& rom, const Song& song, const ChartTimeline* timeline,
               Text name, const Stage* stage, const CastEffects& effects)
      : rom(rom), song(song), timeline(timeline), effects(effects) {
    CollectAliases(name, stage);
    primary = entries.empty() ? nullptr : entries.front();
    CollectActiveFields();
    CollectAnimations();
    PairCompanions();
  }

  // 以原始 UID 去重，同一段动画只加载一次。
  void Add(const AuthEntry* e) {
    if (e && seen.insert(e->uid).second)
      entries.push_back(e);
  }

  // 同一物件集可有多个舞台别名。只有物件集 ID 一致时才合并舞台级动画。
  void CollectAliases(Text name, const Stage* stage) {
    std::string archive_name(name);
    if (stage) {
      if (auto set = rom.FindObjectSet(stage->object_id))
        archive_name = set->name;
      auto add_alias = [&](const std::string& key) {
        auto candidate = rom.FindStage(key);
        if (candidate && stage->object_id == candidate->object_id &&
            aliases.insert(key).second)
          for (int uid : candidate->auth_ids)
            Add(rom.Auth(uid));
      };
      add_alias(std::string(name));
      if (timeline && !timeline->fields.empty()) {
        for (auto cue : timeline->fields)
          if (auto key = song.fields.find(cue.index); key != song.fields.end())
            add_alias(key->second);
      } else {
        for (const auto& [_, key] : song.fields)
          add_alias(key);
      }
      if (entries.empty())
        add_alias(archive_name);
    }
    if (entries.empty())
      Add(rom.Auth(archive_name + "_EFF_001"));
    if (entries.empty())
      Add(rom.Auth(archive_name + "_EFF_000"));
  }

  // 场次号可能重复。逐条记录是否处于本舞台，空名称继承最近的可解析舞台。
  void CollectActiveFields() {
    if (timeline && !timeline->fields.empty()) {
      std::optional<bool> current;
      for (auto cue : timeline->fields) {
        auto it = song.fields.find(cue.index);
        if (it != song.fields.end() && !it->second.empty() &&
            rom.FindStage(it->second)) {
          bool own = aliases.contains(it->second);
          if (!current)
            active.assign(active.size(), own);
          current = own;
        }
        active.push_back(current.value_or(true));
      }
      for (std::size_t j = 0; j < active.size(); ++j)
        if (active[j])
          active_fields.insert(timeline->fields[j].index);
    }
  }

  // 伴随动画和普通场次都使用同一套阵容映射。缺失的来宾动画保持未绑定。
  void CollectAnimations() {
    for (auto& [key, value] : song.chreff) {
      if (!key.starts_with("chreff.") || !key.ends_with(".name"))
        continue;
      std::string prefix = key.substr(0, key.size() - 4);
      if (value.starts_with("EFFCHRPV" + Id3(song.id)) &&
          !song.effects.contains(value) &&
          song.chreff.contains(prefix + "type") &&
          song.chreff.at(prefix + "type") == "AUTH3D") {
        companions.insert(effects.Animation(value));
      }
    }
    for (auto& [field, slots] : song.field_auth) {
      auto key = song.fields.find(field);
      bool own = active.empty()
                     ? key == song.fields.end() || key->second.empty() ||
                           aliases.contains(key->second)
                     : active_fields.contains(field);
      auto frames = song.field_auth_frames.find(field);
      for (auto& [slot, requested] : slots) {
        auto e = rom.Auth(effects.Animation(requested));
        if (!e)
          continue;
        if (own)
          Add(e);
        int mode = -3;
        if (frames != song.field_auth_frames.end() &&
            frames->second.contains(slot))
          mode = frames->second.at(slot);
        fields[e->uid].try_emplace(field, mode);
      }
    }
  }

  // 同一类别可能含多个动画，只需读取一次归档目录。
  std::string Read(const AuthEntry* entry) {
    auto file =
        archives
            .try_emplace(entry->category,
                         rom.Local("auth_3d/" + entry->category + ".farc"))
            .first;
    return file->second.Read(entry->name + ".a3da");
  }

  // PV739 主唱监视器只在角色表声明。须唯一匹配根节点、显隐及播放区间才继承场次。
  void PairCompanions() {
    if (!companions.empty()) {
      std::map<std::string, int> signatures;
      for (auto entry : entries) {
        if (!entry->name.starts_with("STG") || !fields.contains(entry->uid))
          continue;
        auto signature = Anchor(Read(entry));
        if (!signature.empty() &&
            !signatures.try_emplace(signature, entry->uid).second)
          signatures[signature] = -1;
      }
      for (auto& clip : companions) {
        auto entry = rom.Auth(clip);
        if (!entry || fields.contains(entry->uid))
          continue;
        auto match = signatures.find(Anchor(Read(entry)));
        if (match == signatures.end() || match->second < 0)
          continue;
        fields[entry->uid] = fields.at(match->second);
        Add(entry);
      }
    }
  }

  // 单个可选层解析失败仅产生告警。返回值标记主布局是否存在，用于隐藏未绑定代理。
  bool LoadLayers(std::vector<Layer>& layers, StageTextures& textures,
                  std::vector<std::string>& warnings,
                  const std::atomic_bool* stop) {
    bool main = false;
    for (auto entry : entries) {
      CheckLoadCancelled(stop);
      auto data = Read(entry);
      if (data.empty() || data.find("uid_name=") == std::string::npos)
        continue;
      try {
        Layer layer(data, stop);
        if (layer.nodes.empty())
          continue;
        if (entry == primary)
          main = true;
        layer.modes = fields[entry->uid];
        // 普通场次与直接定位共用同一份解释后的模式，纹理、物件和显隐不能各自计时。
        const auto uid = Upper(entry->name);
        if (!active.empty())
          layer.loop_clock.Bind(*timeline, layer.modes, uid, layer.size);
        for (auto& [field, mode] : layer.modes)
          mode = StagePlaybackMode(mode, uid, layer.size);
        if (!active.empty())
          layer.Schedule(*timeline, active);
        for (auto& node : layer.nodes) {
          node.uid = effects.Object(rom, std::move(node.uid));
          for (auto& track : node.textures)
            if (track.pattern >= 0)
              textures.patterns.insert(track.name);
        }
        layers.push_back(std::move(layer));
      } catch (const std::invalid_argument& e) {
        warnings.push_back(entry->name + " " + e.what());
      }
    }
    return main;
  }
};

// 先筛掉占位和无用反射，再按物件 UID 合并外部网格。仅配置反射或含真实 FLOOR 时启用镜面代理。
Layer::BatchMap CollectMeshes(StageScene& scene, const Rom& rom, Text name,
                              const Stage* stage, const fs::path& path,
                              const std::vector<Layer>& layers,
                              StageTextures& textures,
                              StageMeshLoader& loader) {
  Layer::BatchMap names;
  bool placeholder =
      Upper(path.stem().string()) == "STGTST" && Upper(name) != "STGTST";
  bool use_reflection =
      !placeholder && ((stage && stage->has_reflect) ||
                       std::any_of(scene.batches.begin(), scene.batches.end(),
                                   [](const SceneBatch& b) {
                                     return b.material.shader == "FLOOR" &&
                                            !Reflection(Upper(b.name));
                                   }));
  for (std::size_t i = 0; i < scene.batches.size(); ++i) {
    auto uid = Upper(scene.batches[i].name);
    if (HiddenProxy(uid, use_reflection) ||
        (placeholder && uid.starts_with("STGTST"))) {
      scene.batches[i].transforms.clear();
      scene.batches[i].surfaces.clear();
    } else {
      names[uid].push_back(i);
    }
  }
  AddExternal(scene, rom, path, layers, names, use_reflection, textures,
              loader);
  return names;
}

// 必须在外部物件合并之后匹配材质。舞台表按纹理 ID，脚本拍照和 FB05 按原始纹理名。
void BindMaterials(StageScene& scene, const Rom& rom, const Song& song,
                   const Stage* stage, std::string_view stage_name) {
  auto opaque = ForceOpaque(rom, song.id);
  auto frame_names = song.frame_textures;
  for (auto& token : frame_names)
    token = Upper(token);
  auto capture = [&](int image) {
    if (image < 0)
      return -1;
    const auto& texture = scene.images[image];
    // PV604 的手机网格来自另一物件集，视频目标仍由当前舞台的纹理 ID 决定。
    if (stage && stage->movie_texture_id >= 0 &&
        texture.rom_texture_id == std::uint32_t(stage->movie_texture_id)) {
      if (scene.movie_image < 0)
        scene.movie_image = image;
      return SceneMaterial::kMovieFrameSlot;
    }
    if (stage && stage->monitor_texture_id >= 0 &&
        texture.rom_texture_id == std::uint32_t(stage->monitor_texture_id)) {
      if (scene.stage_monitor_image < 0)
        scene.stage_monitor_image = image;
      return SceneMaterial::kStageMonitorSlot;
    }
    if (texture.name.empty())
      return -1;
    auto it = std::find(frame_names.begin(), frame_names.end(), texture.name);
    return it == frame_names.end() ? -1 : int(it - frame_names.begin());
  };
  for (auto& batch : scene.batches) {
    auto& m = batch.material;
    if (!opaque.empty() && opaque.contains(Upper(m.name)))
      batch.transparent = batch.additive = batch.alpha_test = false;
    m.frame_slot = capture(batch.image);
    m.second_frame_slot = capture(m.second_image);
    m.opacity_frame_slot = capture(m.opacity_image);
  }
  if (stage && stage->monitor_texture_id < 0)
    scene_detail::BindSharedMonitor(scene,
                                    scene_detail::DeclaredMonitors(rom, song));
  if (stage && song.mod_definition && song.HasMovie())
    scene_detail::BindRelocatedMovie(scene, stage_name, stage->movie_texture_id);
}

// 不同物件包的同一贴图可能有多个下标。只填空槽，整场核实唯一 ID 后一起发布。
template <typename Matches>
int BindScreen(StageScene& scene, int frame_slot, Matches matches) {
  int selected = -1;
  std::vector<int*> slots;
  for (auto& batch : scene.batches) {
    auto& m = batch.material;
    for (auto [index, slot] :
         {std::pair(batch.image, &m.frame_slot),
          std::pair(m.second_image, &m.second_frame_slot),
          std::pair(m.opacity_image, &m.opacity_frame_slot)}) {
      if (*slot >= 0 || index < 0 || std::size_t(index) >= scene.images.size())
        continue;
      const auto& image = scene.images[index];
      if (!matches(image))
        continue;
      if (selected >= 0 &&
          scene.images[selected].rom_texture_id != image.rom_texture_id)
        return -1;
      if (selected < 0)
        selected = index;
      slots.push_back(slot);
    }
  }
  for (auto* slot : slots)
    *slot = frame_slot;
  return selected;
}
}  // namespace

std::set<std::uint32_t> scene_detail::DeclaredMonitors(const Rom& rom,
                                                       const Song& song) {
  std::set<std::uint32_t> targets;
  for (const auto& [field, name] : song.fields) {
    const auto* stage = rom.FindStage(name);
    if (stage && stage->monitor_texture_id >= 0)
      targets.insert(stage->monitor_texture_id);
  }
  return targets;
}

void scene_detail::BindSharedMonitor(StageScene& scene,
                                     const std::set<std::uint32_t>& targets) {
  if (targets.empty() || scene.stage_monitor_image >= 0)
    return;
  scene.stage_monitor_image = BindScreen(
      scene, SceneMaterial::kStageMonitorSlot, [&](const SceneImage& image) {
        return targets.contains(image.rom_texture_id) && ValidMonitorImage(image);
      });
}

void scene_detail::BindRelocatedMovie(StageScene& scene, std::string_view stage,
                                      int declared_id) {
  if (scene.movie_image >= 0 || declared_id <= 0 || stage.empty())
    return;
  // X Song Pack 的三条非零视频项仍用原编号，mod_tex_db 与物件集同时
  // 增加了 500000。还须匹配本场名称，不能把同场的 FB05 回放当成视频。
  const auto id = std::uint32_t(declared_id) + 500000u;
  const auto name = "F_DIVA_" + Upper(stage) + "_AM_FB04";
  scene.movie_image = BindScreen(
      scene, SceneMaterial::kMovieFrameSlot, [&](const SceneImage& image) {
        return image.rom_texture_id == id && image.name == name && !image.cube &&
               image.width > 0 && image.height > 0;
      });
}

// 仅已绑定动画的网格进入每帧更新列表。主布局中的隐藏代理不能作为静态几何显示。
void StageScene::Layout::Bind(StageScene& scene, const Layer::BatchMap& names,
                              bool main) {
  textures.Reserve(scene);
  std::vector<bool> registered(scene.batches.size());
  for (auto& layer : layers)
    layer.Bind(names, registered, scene, morphs);
  std::erase_if(layers, [](const Layer& layer) {
    return std::none_of(layer.nodes.begin(), layer.nodes.end(),
                        [](const Node& node) { return !node.batches.empty(); });
  });
  bool ground = std::any_of(names.begin(), names.end(), [](const auto& item) {
    return item.first.ends_with("_GND");
  });
  for (auto& [key, indices] : names) {
    bool mirror = Reflection(key);
    bool helper =
        main && ground && !key.ends_with("_GND") && !key.ends_with("_SKY");
    for (Text tag :
         {"_EFF", "_COL_", "_LIT_", "_SHD_", "_DUST", "_TBMZ_", "_NOIZE"})
      helper |= key.find(tag) != Text::npos;
    // 静态反射已烘焙镜像坐标，编号代理只允许由原始动画轨显式显示。
    if (mirror)
      helper = !key.ends_with("_REFLECT");
    for (auto i : indices) {
      auto& batch = scene.batches[i];
      batch.reflection_only = mirror;
      batch.transforms.clear();
      if (registered[i]) {
        if (!batch.surfaces.empty())
          defaults.emplace(i, batch.surfaces.front().uv);
        moving.push_back(i);
      } else if (!helper) {
        batch.transforms.push_back(kIdentity);
      } else {
        batch.surfaces.clear();
      }
    }
  }
}

// 原始表解析、模型合并、纹理绑定、动画绑定依序执行。完成后以第零帧初始化可见性。
StageScene StageScene::Load(const Rom& rom, const Song& song,
                            std::string_view name,
                            const ChartTimeline* timeline,
                            const CastEffects* effects,
                            const std::atomic_bool* stop,
                            std::size_t cache_bytes, StageFormats formats) {
  CheckLoadCancelled(stop);
  auto path = rom.StagePath(name);
  auto stage = rom.FindStage(name);
  auto layout = std::make_shared<Layout>();
  std::vector<std::string> warnings;
  std::optional<CastEffects> defaults;
  if (!effects)
    effects = &defaults.emplace(rom, song, SlotNames{});
  StageSources sources(rom, song, timeline, name, stage, *effects);
  const bool main =
      sources.LoadLayers(layout->layers, layout->textures, warnings, stop);
  StageScene scene;
  Layer::BatchMap names;
  StageDetail detail(cache_bytes, formats);
  {
    // 只在合并本场网格时保留共享纹理库。形变、mip 计算前即归还这块临时内存。
    StageMeshLoader loader(stop, &detail);
    scene = loader.Load(path, &rom, &layout->textures, stage);
    scene.warnings.insert(scene.warnings.end(), warnings.begin(),
                          warnings.end());
    names = CollectMeshes(scene, rom, name, stage, path, layout->layers,
                          layout->textures, loader);
  }
  CheckLoadCancelled(stop);
  BindMaterials(scene, rom, song, stage, name);
  layout->Bind(scene, names, main);
  detail.Apply(scene, stop);
  scene.layout_ = std::move(layout);
  CheckLoadCancelled(stop);
  scene.Sample(0, 0, 0);
  return scene;
}

// 逐帧清除动态实例，静态实例不变。递增的代号保护当帧纹理不被其他动画覆盖。
void StageScene::Sample(int field, double elapsed, double time,
                        const StageClock* playback) {
  if (!layout_)
    return;
  ++generation_;
  for (auto i : layout_->moving) {
    batches[i].transforms.clear();
    batches[i].surfaces.clear();
  }
  Morphs::Frame overrides;
  for (auto& layer : layout_->layers)
    layer.Sample(*this, layout_->textures, layout_->defaults, layout_->morphs,
                 overrides, generation_, field, elapsed, time, playback);
}

}  // namespace anydiva
