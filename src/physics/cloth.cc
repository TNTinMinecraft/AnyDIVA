#include "physics/cloth.h"

#include <cmath>
#include <stdexcept>

namespace anydiva::rig::solver {
namespace {
// 30BFFC 反解整张挂点矩阵。最后一行是 [0 0 0 权重和]，统一的仿射逆假设
// 末项为 1，且奇异时返回单位阵。CLS 求逆失败时保留本列正向矩阵。
Mat AnchorInverse(const Mat& m) {
  const Vec x = Axis(m), y{m[4], m[5], m[6]}, z{m[8], m[9], m[10]};
  const Vec yz = Cross(y, z);
  const float det = Dot(x, yz);
  // 次正规数的倒数可能溢出，部分 ARM 浮点模式还会直接把它当作零。
  if (!std::isnormal(det) || !std::isnormal(m[15]))
    return m;
  const Vec u = yz / det, v = Cross(z, x) / det, w = Cross(x, y) / det;
  const Vec t = -Pos(m) / m[15];
  return {u.x, v.x, w.x, 0, u.y,       v.y,       w.y,       0,
          u.z, v.z, w.z, 0, Dot(u, t), Dot(v, t), Dot(w, t), 1.f / m[15]};
}
}  // namespace

std::pair<ClothBinding, ClothBinding> Grid::Read(const SkinReader& r,
                                                 std::size_t block,
                                                 const std::string& object,
                                                 const Parameters& params) {
  const auto front = r.Name(block), back = r.Name(block + 4);
  name = front;
  auto cols = r.U32(block + 12), rows = r.U32(block + 16);
  r.Require(cols >= 2 && cols <= 512 && rows >= 2 && rows <= 512 &&
                cols * rows <= 16384,
            "Invalid cloth dimensions");
  width = int(cols);
  seam = r.U32(block + 20) & 1;
  settings.Read(params, front, 0);
  std::size_t matrices = r.U32(block + 24), pins = r.U32(block + 28);
  std::size_t n = cols * rows, mesh = r.Mesh(front);
  r.Require(mesh && matrices && pins, "Missing cloth data");
  std::string prefix = object + "/" + front + "/";
  ClothBinding primary{prefix, r.Mapping(r.U32(block + 36), mesh, n)}, reverse;
  if (!back.empty() && r.U32(block + 40)) {
    if (auto other = r.Mesh(back))
      reverse = {prefix, r.Mapping(r.U32(block + 40), other, n)};
  }
  ReadPositions(r, primary, mesh, n);
  ReadAnchors(r, pins, matrices);
  Prepare(prefix);
  return {std::move(primary), std::move(reverse)};
}

void Grid::ReadPositions(const SkinReader& r, const ClothBinding& primary,
                         std::size_t mesh, std::size_t n) {
  drawn.resize(n);
  std::vector<bool> seen(n);
  auto positions = r.object + r.U32(mesh + 40);
  r.Check(positions, primary.points.size(), 12);
  for (std::size_t v = 0; v < primary.points.size(); ++v) {
    int index = primary.points[v];
    auto value = r.ReadVector(positions + 12 * v);
    r.Require(!seen[index] || Length2(value - drawn[index]) < 1.e-10f,
              "Conflicting cloth positions");
    seen[index] = true;
    drawn[index] = value;
  }
  r.Require(std::find(seen.begin(), seen.end(), false) == seen.end(),
            "Incomplete cloth grid");
}

void Grid::ReadAnchors(const SkinReader& r, std::size_t pins,
                       std::size_t matrices) {
  r.Check(pins, width, 104);
  anchors.resize(width);
  for (auto& column : anchors) {
    column.clear();
    float total = 0;
    for (int j = 0; j < 4; ++j) {
      auto pos = pins + 40 + 16 * j;
      float weight = r.Number(pos + 4);
      if (weight <= 0)
        continue;
      auto index = r.U32(pos + 8);
      r.Require(index < 32, "Invalid cloth bind index");
      column.push_back({r.Name(pos), weight, r.Matrix(matrices + 64 * index)});
      total += weight;
    }
    // 30BE5D 直接累加原始权重，重新归一化会改变挂点位置和恢复力方向。
    r.Require(total > 1.e-6f && std::isfinite(total), "Unbound cloth column");
    pins += 104;
  }
}

Mat Grid::Tangent(const std::vector<Vec>& p, int i) const {
  int c = i % width, n = int(p.size());
  int left = c ? i - 1 : seam ? i + width - 1 : i;
  int right = c < width - 1 ? i + 1 : seam ? i - width + 1 : i;
  Vec x = Unit(p[right] - p[left], {1, 0, 0});
  Vec down = p[i + width < n ? i + width : i] - p[i >= width ? i - width : i];
  Vec normal =
      Unit(Cross(x, std::abs(x.y) < .9f ? kUp : Vec{0, 0, 1}), {0, 0, 1});
  Vec z = Unit(Cross(x, down), normal);
  return Basis(x, Cross(z, x), z);
}

void Grid::Prepare(const std::string& prefix) {
  int n = int(drawn.size());
  previous.resize(n);
  points.resize(n);
  side.resize(width);
  frames.resize(width);
  column.resize(n / width);
  angles.resize(n);
  for (int i = 0; i < n; ++i) {
    Point& q = points[i];
    q.name = prefix + std::to_string(i);
    q.rest = drawn[i];
    q.inverse_frame = Inverse(Tangent(drawn, i));
    if (i < width)
      continue;
    Vec d = drawn[i] - drawn[i - width];
    q.length = Length(d);
    if (q.length < 1.e-7f)
      throw std::runtime_error("Zero length cloth edge");
    q.direction = d / q.length;
    q.aim = Aim(Identity(), q.direction, kFreeHinge, 1);
    if (i % width)
      q.width = Length(drawn[i] - drawn[i - 1]);
  }
}

Mat Grid::AnchorFrame(const Frame& input, int c) const {
  Mat m{};
  for (const auto& joint : anchors[c]) {
    auto frame = input.Joint(joint.name, joint.bind, "kl_kosi_etc_wj");
    auto deformation = Mul(frame, joint.inv);
    for (int k = 0; k < 16; ++k)
      m[k] += deformation[k] * joint.weight;
  }
  return m;
}

void Grid::Attach(const Frame& input, std::vector<Vec>& p) {
  for (int c = 0; c < width; ++c) {
    frames[c] = AnchorFrame(input, c);
    p[c] = TransformPoint(frames[c], points[c].rest);
  }
}

void Grid::Constrain(std::vector<Vec>& p) {
  int n = int(p.size());
  for (int i = n - width - 1; i >= width; --i)
    p[i] = Cap(p[i], p[i + width], points[i + width].length);
  for (int row = width; row < n; row += width) {
    int last = row + width - 1;
    std::copy_n(p.begin() + row, width, side.begin());
    for (int i = last - 1; i >= row; --i)
      p[i] = Cap(p[i], p[i + 1], points[i + 1].width);
    for (int c = 1; c < width; ++c)
      side[c] = Cap(side[c], side[c - 1], points[row + c].width);
    if (seam) {
      p[last] = Cap(p[last], p[row], points[last].width);
      side[0] = Cap(side[0], side.back(), points[row + 1].width);
    }
    for (int c = 0; c < width; ++c)
      p[row + c] = (p[row + c] + side[c]) * .5f;
  }
}

void Grid::BlendColumn(int column, const Mat& anchor, const Mat& root,
                       const Recording& recording, int layer,
                       const MotionLayer& motion) {
  Mat frame = root;
  Vec origin = Pos(anchor), prior = origin;
  for (int i = width + column; i < int(points.size()); i += width) {
    Vec target = TransformPoint(
        anchor,
        recording.clips[layer]->Tip(track_offset + i - width, motion.frame));
    Vec delta = target - origin;
    Vec d{Dot(Axis(frame), delta),
          Dot(Vec{frame[4], frame[5], frame[6]}, delta),
          Dot(Vec{frame[8], frame[9], frame[10]}, delta)};
    float y = std::atan2(-d.z, std::sqrt(d.x * d.x + d.y * d.y)),
          z = std::atan2(d.y, d.x);
    Opd::SpanPose next{points[i].length, y, z};
    if (layer == int(recording.clips.size()) - 1)
      angles[i] = next;
    else
      angles[i].Blend(next, motion.weight);
    frame = Mul(frame, Mul(RotZ(z), RotY(y)));
    origin += Axis(frame) * Length(target - prior);
    prior = target;
  }
}

void Grid::Replay(std::vector<Vec>& p, const Frame& input,
                  const Recording& recording) {
  Attach(input, p);
  for (int c = 0; c < width; ++c) {
    Mat anchor = frames[c];
    Position(anchor, p[c]);
    Mat root = Mul(anchor,
                   Aim(Identity(), points[width + c].direction, kFreeHinge, 0));
    for (int layer = int(recording.clips.size()) - 1; layer >= 0; --layer)
      BlendColumn(c, anchor, root, recording, layer, input.layers[layer]);
    for (int i = width + c; i < int(points.size()); i += width) {
      root = angles[i].Apply(root);
      p[i] = p[i - width] + Axis(root) * points[i].length;
    }
  }
}

void Grid::Collide(Vec& tip, const Stage* stage, float ground) const {
  if (stage) {
    for (const auto& body : stage->solids)
      body.PushCloth(tip, settings.radius);
    for (const auto& body : stage->attached.shapes)
      body.PushCloth(tip, settings.radius);
  }
  for (const auto& body : settings.shapes)
    body.PushCloth(tip, settings.radius);
  if (ground < 1001 && tip.y < ground)
    tip.y = ground;
}

void Grid::Predict(GridState& grid, Vec wind, Vec acceleration, bool relax) {
  auto& p = grid.p;
  const auto& v = grid.velocity;
  Vec breeze = wind * (settings.wind / kStepsPerSecond) + acceleration;
  float force = settings.force;
  for (int row = width; row < int(points.size());
       row += width, force *= settings.gain) {
    for (int c = 0; c < width; ++c) {
      int i = row + c;
      Vec d = TransformVector(frames[c], points[i].direction);
      previous[i] = p[i];
      // 首帧松弛仅在上一速度向下时继承惯性。
      float retain = relax ? (v[i].y < 0 ? 1.f : 0.f) : settings.air;
      p[i] += v[i] * retain + force * d + breeze;
    }
  }
}

void Grid::Project(GridState& grid, const Stage* stage, float ground,
                   float ticks) const {
  auto& p = grid.p;
  if (!(ticks > 0)) {
    std::copy(previous.begin() + width, previous.end(), p.begin() + width);
    return;
  }
  Limits limits{-settings.hinge_y, settings.hinge_y, -settings.hinge_z,
                settings.hinge_z};
  for (int i = width; i < int(points.size()); ++i) {
    Vec above = p[i - width];
    // 预测和横向约束已完成整步。CLS 在接触解算前后各应用一次步长比例。
    Vec candidate =
        ticks == 1.f ? p[i] : previous[i] + (p[i] - previous[i]) * ticks;
    Vec tip = Cap(candidate, above, points[i].length);
    Collide(tip, stage, ground);
    // 按原始 CLS 规则，所有铰链共用首列的参考朝向。
    Mat local = Mul(frames[0], points[i].aim);
    Vec end =
        above + Axis(Aim(local, tip - above, limits, 1)) * points[i].length;
    p[i] = ticks == 1.f ? end : tip + (end - tip) * ticks;
    grid.velocity[i] = (p[i] - previous[i]) / ticks;
  }
}

// 30BFCF 将每列蒙皮矩阵的原点移至实际锚点。30BBB5–30BCE9 只跟随位置，
// 不旋转普通步的惯性，也不把同一列的第一行位移重复加到后续各行。
void Grid::Transport(GridState& grid, const Mat& pelvis, bool initial,
                     bool resumed, float follow) const {
  const bool has_anchors =
      !initial && grid.anchors.size() == std::size_t(width);
  const bool tracking = has_anchors && follow > 0 &&
                        grid.local_position.size() == grid.p.size() - width;
  // 一次性恢复入口 30C060 的触发条件仍不明确。无普通跟随时沿用已有换位判据，
  // 不用场号或相机指令推断运动。重新出现时以当前挂点接回，避免叠加两次补偿。
  grid.transported =
      !initial &&
      (resumed ||
       (!tracking && (Length2(Pos(pelvis) - Pos(grid.carrier)) > .16f * .16f ||
                      RotationTrace(grid.carrier, pelvis) < 2.2f)));
  grid.anchors.resize(width);
  for (int c = 0; c < width; ++c) {
    Mat anchor = frames[c];
    Position(anchor, grid.p[c]);
    grid.velocity[c] =
        initial || grid.transported ? Vec{} : grid.p[c] - previous[c];
    if (grid.transported) {
      // 只有 OPD 转回实时后尚无参考列时，才用骨盆变换兜底。旋转速度及重现清速
      // 属于已有的离散换位保护，与原版已确认的常规跟随分开。
      const Mat delta = has_anchors
                            ? Mul(anchor, AnchorInverse(grid.anchors[c]))
                            : Mul(pelvis, Inverse(grid.carrier));
      for (int i = width + c; i < int(points.size()); i += width) {
        grid.p[i] = TransformPoint(delta, grid.p[i]);
        grid.velocity[i] =
            resumed ? Vec{} : TransformVector(delta, grid.velocity[i]);
        grid.prior_edge[i - width] =
            TransformVector(delta, grid.prior_edge[i - width]);
      }
    } else if (tracking) {
      for (int i = width + c; i < int(points.size()); i += width) {
        const Vec target =
            TransformPoint(anchor, grid.local_position[i - width]);
        grid.p[i] = Lerp(grid.p[i], target, follow);
      }
    }
    grid.anchors[c] = anchor;
  }
  grid.carrier = pelvis;
}

// 30CF1B–30CFB5 在约束完成后回写自由点。局部速度只乘线性部分，不能带入挂点平移。
void Grid::CacheLocal(GridState& grid) const {
  grid.local_position.resize(grid.p.size() - width);
  grid.local_velocity.resize(grid.p.size() - width);
  for (int c = 0; c < width; ++c) {
    const Mat local = AnchorInverse(grid.anchors[c]);
    for (int i = width + c; i < int(points.size()); i += width) {
      grid.local_position[i - width] = TransformPoint(local, grid.p[i]);
      grid.local_velocity[i - width] = TransformVector(local, grid.velocity[i]);
    }
  }
}

// 显示起点是补偿前的实际边。积分起点由 predict 在补偿后单独保存，二者用途不同。
void Grid::RememberEdges(GridState& grid) const {
  grid.prior_edge.resize(grid.p.size() - width);
  for (int i = width; i < int(points.size()); ++i)
    grid.prior_edge[i - width] = grid.p[i] - grid.p[i - width];
}

void Grid::SeedRows(GridState& grid, const Stage* stage, float ground) const {
  auto& p = grid.p;
  for (int i = width; i < int(points.size()); ++i) {
    Vec d = TransformVector(frames[i % width], points[i].direction);
    p[i] = p[i - width] + Unit(d - kUp * kGravity, -kUp) * points[i].length;
    Collide(p[i], stage, ground);
  }
  std::fill(grid.velocity.begin(), grid.velocity.end(), Vec{});
}

void Grid::Step(GridState& grid, const Frame& input, bool initial, bool resumed,
                const Stage* stage, float scale, Vec acceleration,
                float follow) {
  auto& p = grid.p;
  if (!initial)
    RememberEdges(grid);
  std::copy_n(p.begin(), width, previous.begin());
  Attach(input, p);
  Transport(grid, input.Joint("kl_kosi_etc_wj", Identity()), initial, resumed,
            follow);
  // 30BCF7 的步长判断晚于位置跟随。零步长不积分、不更新局部快照，也不清除惯性。
  if (!initial && !(scale > 0))
    return;
  // 首行最后一个挂点决定整片布料采用的地面高度。
  float ground = stage ? stage->Floor(p[width - 1], settings.radius) : -1000.f;
  if (initial)
    SeedRows(grid, stage, ground);
  for (int pass = 0; pass < (initial ? 16 : 1); ++pass) {
    // 30F110 的全局替代向量只替换重力，风和按行衰减的恢复力仍由 predict 叠加。
    // 5972F9 在预热前调用 597330，用舞台风覆盖配置时写入的角色风。
    Predict(grid, input.stage_wind, acceleration, initial);
    Constrain(p);
    Project(grid, stage, ground, initial ? 1.f : scale);
  }
  if (initial) {
    std::fill(grid.velocity.begin(), grid.velocity.end(), Vec{});
    RememberEdges(grid);
  }
  // 初始化的内部松弛不写快照，只有清速后的最终姿态可作为首次普通步的参考。
  CacheLocal(grid);
}

void Grid::Interpolate(const GridState& grid, const Frame& input,
                       float fraction) {
  Attach(input, drawn);
  const bool has_prior = grid.prior_edge.size() == grid.p.size() - width;
  for (int c = 0; c < width; ++c) {
    // 同一张布的两端可能分别绑定在左右腿上。显示子帧使用本列的参考方向，不复用骨盆。
    const Mat adjust = grid.transported
                           ? Mul(frames[c], AnchorInverse(grid.anchors[c]))
                           : Identity();
    for (int i = width + c; i < int(points.size()); i += width) {
      const Vec current = grid.p[i] - grid.p[i - width];
      const Vec prior = has_prior ? grid.prior_edge[i - width] : current;
      // 混合多个骨骼的挂点可能改变边长，方向和长度须分别插值。
      float span = (1 - fraction) * Length(prior) + fraction * Length(current);
      Vec edge =
          Unit(Lerp(prior, current, fraction), Unit(current, -kUp)) * span;
      drawn[i] = drawn[i - width] +
                 (grid.transported ? TransformVector(adjust, edge) : edge);
    }
  }
}

bool Grid::AllowsEdge(int index, Vec edge) const {
  Vec d = TransformVector(Inverse(Mul(frames[0], points[index].aim)), edge);
  float y = std::atan2(-d.z, d.x),
        z = std::atan2(d.y, std::sqrt(d.x * d.x + d.z * d.z));
  return std::abs(y) <= settings.hinge_y + 1.e-5f &&
         std::abs(z) <= settings.hinge_z + 1.e-5f;
}

bool Grid::KeepsWidth(int i, Vec end) const {
  int c = i % width;
  if (c && !PreservesWidth(drawn[i], end, drawn[i - 1], points[i].width))
    return false;
  if (c + 1 < width &&
      !PreservesWidth(drawn[i], end, drawn[i + 1], points[i + 1].width))
    return false;
  if (seam && !c &&
      !PreservesWidth(drawn[i], end, drawn[i + width - 1], points[i + 1].width))
    return false;
  if (seam && c == width - 1 &&
      !PreservesWidth(drawn[i], end, drawn[i - width + 1], points[i].width))
    return false;
  return true;
}

void Grid::FitColumn(int c, const Stage* stage, float ground,
                     const physics_detail::ClothContact& contact) {
  int rows = int(points.size()) / width, start = rows;
  column[0] = drawn[c];
  for (int row = 1; row < rows; ++row) {
    int i = row * width + c;
    Vec old = drawn[i], edge = old - drawn[i - width], above = column[row - 1];
    Vec before = contact.Depth(old), delta = before;
    column[row] = old;
    if (start == rows && Length2(before) <= kDisplayGap2)
      continue;
    start = std::min(start, row);
    Vec end = contact.Fit(old, above, edge, delta);
    if (Length2(delta) > std::max(kDisplayGap2, Length2(before)) ||
        Length2(end - old) > .015f * .015f)
      return;
    if (!AllowsEdge(i, end - above) || !KeepsWidth(i, end))
      return;
    if (!StageClear(stage, old, end, settings.radius, ground))
      return;
    if (row > 1) {
      float prior =
          Dot(Unit(edge), Unit(drawn[i - width] - drawn[i - 2 * width]));
      float next = Dot(Unit(end - above), Unit(above - column[row - 2]));
      if (next < std::min(0.f, prior - .001f))
        return;
    }
    column[row] = end;
  }
  for (int row = start; row < rows; ++row)
    drawn[row * width + c] = column[row];
}

void Grid::Draw(const GridState& grid, const Frame& input, PhysicsPose& skin,
                const Mat& inv, float fraction, const Recording& recording,
                const Stage* stage) {
  if (!recording.clips.empty()) {
    Replay(drawn, input, recording);
    for (auto& p : drawn)
      p = TransformPoint(inv, p);
  } else {
    // 切姿态前即使取左端的整步解，外层载体仍可能在移动。首行必须跟着显示骨架。
    if (fraction < 1 || (!input.layers.empty() && input.layers.front().held))
      Interpolate(grid, input, fraction);
    else
      drawn = grid.p;
    physics_detail::ClothContact contact{settings.shapes, settings.radius};
    if (stage) {
      contact.solids = stage->solids;
      contact.attached = stage->attached.shapes;
    }
    if (!contact.Empty()) {
      // 同一物理步可能先画子帧再画整帧，校验角界时不能沿用旧的首列矩阵。
      if (fraction >= 1)
        frames[0] = AnchorFrame(input, 0);
      float ground =
          stage ? stage->Floor(drawn[width - 1], settings.radius) : -1000.f;
      for (int c = 0; c < width; ++c)
        FitColumn(c, stage, ground, contact);
    }
    for (auto& p : drawn)
      p = TransformPoint(inv, p);
  }
  for (int i = 0; i < int(points.size()); ++i) {
    auto& q = points[i];
    Mat m = Mul(Tangent(drawn, i), q.inverse_frame);
    Position(m, drawn[i] - TransformVector(m, q.rest));
    skin[q.name] = m;
  }
}
}  // namespace anydiva::rig::solver
