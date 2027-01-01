#ifndef ANYDIVA_SRC_PHYSICS_SOLVER_COMMON_H_
#define ANYDIVA_SRC_PHYSICS_SOLVER_COMMON_H_

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <filesystem>
#include <istream>
#include <map>
#include <numbers>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "animation/motion.h"
#include "animation/rig_math.h"
#include "physics/opd.h"
#include "physics/osage_route.h"
#include "physics/physics.h"
#include "physics/physics_collision.h"
#include "physics/physics_display.h"
#include "physics/physics_skin.h"
#include "physics/step_units.h"

namespace anydiva::rig::solver {
using physics_detail::Collider;
using physics_detail::kContactTolerance2;
using physics_detail::kDisplayGap2;
using physics_detail::PreservesWidth;
using physics_detail::SkinReader;
inline constexpr Vec kUp{0, 1, 0};
inline constexpr float kPi = std::numbers::pi_v<float>;
using Limits = std::array<float, 4>;
inline constexpr Limits kFreeHinge{-kPi, kPi, -kPi, kPi};

// 链段沿局部 X 轴推进。保留父矩阵中的缩放，以免改变段长。
inline Vec Axis(const Mat& m) {
  return {m[0], m[1], m[2]};
}

// 只改写平移列，保留父节点原有方向。
inline void Position(Mat& m, Vec p) {
  m[12] = p.x;
  m[13] = p.y;
  m[14] = p.z;
}

// 从关节原点沿局部 X 轴前进一个段长，得到子关节的参考系。
inline Mat Shifted(Mat m, float step) {
  Position(m, Pos(m) + Axis(m) * step);
  return m;
}

// 按原始资源的 Z、Y、X 矩阵乘积组合欧拉角，各分量用弧度。
inline Mat Rotation(Vec r) {
  return Mul(RotZ(r.z), Mul(RotY(r.y), RotX(r.x)));
}

// 把布面切线、副切线与法线写入列主序的局部基底。
inline Mat Basis(Vec x, Vec y, Vec z) {
  return {x.x, x.y, x.z, 0, y.x, y.y, y.z, 0, z.x, z.y, z.z, 0, 0, 0, 0, 1};
}

// 仅截断超过上限的向量，保留方向及较短的位移。
inline Vec Limit(Vec v, float radius) {
  float d = Length2(v);
  return d > radius * radius ? v * (radius / std::sqrt(d)) : v;
}

// 将端点约束在以 a 为球心的闭球内，保留未拉紧的段。
inline Vec Cap(Vec p, Vec a, float radius) {
  return a + Limit(p - a, radius);
}

// 区分有效绑定姿态与蒙皮表中缺失的中间节点。
inline bool Usable(const Mat& m) {
  return m[15] != 0 && Length2(Axis(m)) > .01f;
}

// 绑定和蒙皮查找共用缺省策略。返回值借用表项或 fallback 的存储。
inline const Mat& Deformation(const PhysicsPose& pose, const std::string& key,
                              const Mat& fallback) {
  auto it = pose.find(key);
  return it != pose.end() ? it->second : fallback;
}

// 按 47FE4E 在父关节局部空间分解 Y/Z 铰链角（弧度），保留两个横轴的扭转。
// order=1 先 Y 后 Z，其余先 Z 后 Y。子链依赖父链的横轴，不能仅重建 X 轴。
inline Mat Aim(const Mat& frame, Vec direction, const Limits& limits,
               int order) {
  Vec d{Dot(Axis(frame), direction),
        Dot(Vec{frame[4], frame[5], frame[6]}, direction),
        Dot(Vec{frame[8], frame[9], frame[10]}, direction)};
  float y, z;
  if (order == 1) {
    y = std::atan2(-d.z, d.x);
    z = std::atan2(d.y, std::sqrt(d.x * d.x + d.z * d.z));
  } else {
    z = std::atan2(d.y, d.x);
    y = std::atan2(-d.z, std::sqrt(d.x * d.x + d.y * d.y));
  }
  Mat ry = RotY(std::clamp(y, limits[0], limits[1]));
  Mat rz = RotZ(std::clamp(z, limits[2], limits[3]));
  return Mul(frame, order == 1 ? Mul(ry, rz) : Mul(rz, ry));
}

// 资源标识符仅统一 ASCII 字母大小写，避免系统区域设置影响索引。
std::string Lower(std::string_view text);

// 装备、动作覆盖与舞台共用的键值文本。与二进制骨骼名一致，键和值统一小写。
struct Parameters {
  std::unordered_map<std::string, std::string> data;
  // 文件缺失或超限时保留调用方的默认值。
  bool Read(const std::filesystem::path& path);
  // 兼容带 UTF-8 BOM 和 CRLF 的原始参数文件。
  void Parse(std::istream& in);
  // 缺少可选的骨骼名或引用时返回空串。
  std::string Name(const std::string& key) const;
  // 只接受有限浮点数，并按字段定义限制范围。
  float Number(const std::string& key, float def = 0, float lo = -1.e5f,
               float hi = 1.e5f) const;
  // 只转换原始文件中的度数。缺键时直接继承已转换的弧度值。
  float Angle(const std::string& key, float def = 0) const;
  // 从共同前缀的 x、y、z 字段读取局部偏移或平面法向。
  Vec Offset(const std::string& key) const;
};

// 挂点和偏移保留在骨骼局部空间，Settings::Update 每步生成世界空间碰撞体。
struct Body {
  int type;
  std::string a, b;
  Vec start, end;
  float radius, friction;
};

// BOC 跨链约束的两端是源链与目标链各自的局部节点序号。
struct Link {
  int start;
  std::string target;
  int end;
};

struct Settings {
  float air, force, gain, friction, wind, stiffness, cancel, radius;
  Vec angles, initial;
  int order, collision{};  // 保留符号。分阶段判断与主链段碰撞读取同一个字段。
  OsageRoute route{};  // 对象全表开关与当前根类型共同决定普通播放和预演的分配。
  int normal_refs{};
  float hinge_y, hinge_z;
  std::string target;
  std::vector<Link> links;
  std::vector<Body> bodies;
  std::vector<Collider> shapes;
  std::vector<float>
      axial;  // 仅自由点。首项为根 force，后续每节按 float 乘一次 force_gain。

  // 读取链或布片的根参数，count 为 OSG 节点数，CLS 传 0。
  void Read(const Parameters& p, const std::string& name, int count);

  /// i 从第一个自由点算起。直接构造的诊断链没有经过 Read，仍按相同舍入顺序取值。
  float Axial(std::size_t i) const {
    if (i < axial.size())
      return axial[i];
    float value = force;
    for (std::size_t j = 0; j < i; ++j)
      value *= gain;
    return value;
  }

  // 同一份局部参数既用于物理步也用于显示帧调试。平面终点表示法向，盒终点表示尺寸。
  template <class F>
  void VisitShapes(const PhysicsPose& joints, F emit) const {
    for (const auto& body : bodies) {
      auto a = joints.find(body.a);
      if (a == joints.end())
        continue;
      Vec start = TransformPoint(a->second, body.start), end{};
      switch (body.type) {
        case 2:
        case 4: {
          auto b = joints.find(body.b);
          if (b == joints.end())
            continue;
          end = TransformPoint(b->second, body.end);
          break;
        }
        case 3:
          end = TransformVector(a->second, body.end);
          break;
        case 5:
          end = body.end;
          break;
        default:
          break;
      }
      emit(Collider(body.type, start, end, body.radius, body.friction));
    }
  }

  // 每步只变换一次，随后各节点按原始顺序测试碰撞。
  void Update(const PhysicsPose& joints);
};

/// 舞台静态碰撞物、挂接碰撞物与分区地面，坐标单位为米。
struct Stage {
  float x{}, z{}, width{}, height{}, inside = -1000, outside = -1000;
  bool has_ring{};  // 完整的六项参数才覆盖 stage_data，包括显式关闭地面。
  Settings attached{};
  std::vector<Collider> solids;

  // 30A540（OSG）和 30CB1C（CLS）只把矩形的下边界向外扩展一个半径。
  float Floor(Vec p, float r) const {
    return (p.x >= x - r && p.x <= x + width && p.z >= z - r &&
                    p.z <= z + height
                ? inside
                : outside) +
           r;
  }

  // 分开保存静态几何体和随关节移动的碰撞体，两者的碰撞次序不同。
  bool Read(const std::filesystem::path& path);
  void Parse(const Parameters& parameters);
};

// 角色接触不能以压入地面或舞台为代价。ground 与各节点使用相同的碰撞半径。
inline bool StageClear(const Stage* stage, Vec old, Vec next, float radius,
                       float ground) {
  if (ground < 1001 &&
      next.y < std::min(ground, old.y) - physics_detail::kDisplayGap)
    return false;
  if (!stage)
    return true;
  return physics_detail::ClearsStage(stage->solids, old, next, radius) &&
         physics_detail::ClearsStage(stage->attached.shapes, old, next, radius);
}

/// 单次模拟的只读输入，所有视图仅在当前步内有效。
struct Frame {
  const PhysicsPose& skin;
  const Mat& model;
  Vec wind;
  const PhysicsPose* joints;
  std::span<const MotionLayer> layers;
  OsageClock osage_clock{};
  Vec stage_wind = wind;  ///< 未乘 WIND 的舞台风，独立调用默认与角色风相同。

  /// 动作采样器在混合期间提交旧层和当前层。积分与缓存必须使用同一次步长判定。
  float HairStep(float actor, bool merged = false) const {
    return osage_clock.Step(actor, merged, layers.size() > 1);
  }

  /// CLS 布料使用普通对象更新的实际步长。原版衣物入口
  /// 同时读取基础推进值 G、运行时倍率 M 和角色倍率。混合动作仍由
  /// OsageClock::Step 保持一整步，避免把层混合误当成墙钟推进。
  float ClothStep(float actor) const { return HairStep(actor, true); }

  // 返回世界空间绝对关节矩阵。缺少动画关节时，用蒙皮矩阵乘绑定姿态还原。
  Mat Joint(const std::string& name, const Mat& bind,
            const std::string& fallback = {}) const {
    if (joints) {
      auto j = joints->find(name);
      if (j != joints->end())
        return Mul(model, j->second);
    }
    Mat parent = Deformation(skin, fallback, Identity());
    return Mul(model, Mul(Deformation(skin, name, parent), bind));
  }
};

// 一个原始对象共用一份 OPD 通道表。clips 与当前动画层一一对应，缺层时整组清空。
struct Recording {
  std::string object;
  int count{};
  std::vector<const Opd*> clips;
  std::vector<Opd::Cursor> cursors;
  // 普通内置表与专用绑定各自保存 O+1B8。专用编号按装载顺序递增。
  bool embedded_full{};
  std::vector<unsigned> full_profiles;

  /// 只在切换装备参数时查找，普通播放不按帧重扫关联表。
  bool FullStages(unsigned id) const {
    return id ? std::binary_search(full_profiles.begin(), full_profiles.end(),
                                   id)
              : embedded_full;
  }
};
}  // namespace anydiva::rig::solver

#endif  // ANYDIVA_SRC_PHYSICS_SOLVER_COMMON_H_
