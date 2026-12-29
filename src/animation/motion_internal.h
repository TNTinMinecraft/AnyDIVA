#ifndef ANYDIVA_SRC_ANIMATION_MOTION_INTERNAL_H_
#define ANYDIVA_SRC_ANIMATION_MOTION_INTERNAL_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "animation/motion.h"
#include "animation/rig_math.h"
#include "resources/dsc.h"
#include "resources/rom.h"

namespace anydiva::mot {

using rig::Mat;
using rig::Vec;
/// 按控制表重排的 MOT 标量。前 576 个为关节输入，末 7 个保留原始外层通道。
using Values = std::array<float, 583>;
/// 完整骨架按节点寻址。局部旋转和累计变换均采用列向量，父矩阵左乘。
using Matrices = std::array<Mat, 201>;
using Bytes = std::vector<std::uint8_t>;
namespace fs = std::filesystem;

/// 只归一化标识符里的 ASCII 字母，保留其他字节。
std::string Upper(std::string_view value);
/// 在分配内存前验证普通文件及字节上限，空文件或短读抛出异常。
Bytes LoadFile(const fs::path& file, std::size_t limit);

/// 只借用底层字节。所有位置均为相对文件开头的字节偏移。
struct Reader {
  std::span<const std::uint8_t> bytes;
  /// 以 64 位运算验证 count 个定长记录完全落在文件内。
  void Check(int at, int count, int stride = 1) const;
  /// 读取小端有符号 32 位整数。
  int Word(int at) const;
  /// 读取小端无符号 16 位整数。
  int Half(int at) const;
  /// 保留原位模式读取小端单精度浮点数。
  float Number(int at) const;
  /// 解引用 32 位字符串偏移，限定终止符的最大搜索范围。
  std::string Name(int at) const;
};

/// node、parent 和 pole 指向完整节点，position 指向静态位置，offset 指向 MOT 标量。
struct Control {
  int type{}, node{}, offset{}, parent{}, pole{}, position{};
  bool auxiliary{};
};

/// 将 bone_data.bin 的紧凑父级、控制项和静态位置映射到 201 节点的完整骨架。
struct Skeleton {
  std::array<Control, 185> controls;
  std::array<Vec, 195> positions;
  std::array<std::string, 201> names;
  std::unordered_map<std::string, int> lookup;
  /// 按名称查完整节点号，找不到时返回 -1。
  int Find(std::string_view name) const;
  /// 解析 CMN 或角色骨架，验证父级在前、链长为正和各表计数一致。
  explicit Skeleton(const Rom& rom, std::string_view code);
};

/// MOT 片段共享只读动作库字节，曲线保留原始键值偏移，支持任意顺序采样。
struct Clip {
  int frames{};
  std::string name;
  std::string set;
  int motion_id = -1;
  /// frame 是片段局部帧，越界时钳到首尾，输出覆盖全部 583 个标量。
  void Sample(double frame, Values& out) const;
  /// 只取 CMN 根位置和外层位置、旋转，供共点腹部回采。其他通道保持原值。
  void SampleRoot(double frame, Values& out) const;
  /// 只取 MOT 外层位移的三个通道，单位为米。用于判断同一片段内部的瞬间重新摆位。
  Vec OuterPosition(double frame) const;
  /// 只取外层欧拉角的三个通道，单位为弧度。保留原始圈数，供相邻固定步检查回绕。
  Vec OuterRotation(double frame) const;
  /// 无脚本标记时先查询大幅跳变的候选键，避免每个显示子帧都重建四份骨架。
  bool MayCutAtHead(double first, double step) const;
  /// 按库内序号和 mot_db 关节偏移表解析曲线，拒绝缺失和重复的关节。
  Clip(std::string name, std::shared_ptr<const Bytes> bank, int index,
       std::span<const int> offsets);

 private:
  struct Curve {
    int times{}, values{}, stride{}, keys{};
    float constant{};
    std::vector<int> order;
  };

  std::array<Curve, 583> curves_;
  std::vector<std::uint16_t> head_keys_;
  std::shared_ptr<const Bytes> bytes_;
  /// 按重排后的通道索引相邻整键，记录候选区间的右端局部帧号。
  void IndexHeadKeys();
  /// 按帧二分查键，常数、零切线及显式切线曲线使用各自的采样规则。
  float At(const Curve& curve, float frame) const;
};

using ClipPtr = std::shared_ptr<const Clip>;

/// 只在一对相邻固定步之间检查 MOT 跳变。first 为左侧局部帧，step 为每步局部帧数。
/// 只读原片段，不依赖上次显示时刻，不影响普通 MOT 曲线与混合层。
bool StraddlesCut(const Clip& clip, const Skeleton& skeleton, double first,
                  double step, bool boundary);

/// 在同一片段的脚本边界复核连续四个固定步的挂点。整步搬移与左侧显示子帧使用同一判据。
bool IsolatedHeadJump(const Clip& clip, const Skeleton& skeleton, double first,
                      double step, bool marked);

/// 在保持左端姿态的帧间区间，单独恢复仍连续的 MOT 外层位移。参数使用片段局部帧。
void FollowCarrier(const Clip& clip, double first, double display, double step,
                   Values& values);

/// 仅在角色装载期间缓存动作库。片段持有共享字节，缓存销毁后仍可播放。
class Library {
 public:
  /// 建立 CMN 关节重排表及按角色划分的公共姿势槽。
  explicit Library(const Rom& rom, const Skeleton& source);
  /// 按动作名延迟载入对应库，找不到索引或路径时返回空指针。
  ClipPtr Get(std::string_view name);
  /// 优先读取角色的公共槽，未绑定时尝试指定的动作名。
  ClipPtr Common(std::string_view character, int slot,
                 std::string_view fallback = {});

 private:
  const Rom& rom_;
  std::vector<int> offsets_;
  std::map<std::string, std::vector<std::string>> poses_;
  std::map<std::string, std::shared_ptr<const Bytes>> banks_;
  std::map<std::string, ClipPtr> clips_;
};

/// 从已验证的 MOT 通道偏移读取三元组，含义由控制类型决定。
inline Vec Read(const Values& values, int at) {
  return {values[at], values[at + 1], values[at + 2]};
}

/// 将弧度制局部欧拉角构造成 Rz * Ry * Rx。
Mat Rotation(Vec angles);
/// 提取与 rotation 同序的欧拉角，在俯仰奇点令 X 为零。
Vec Angles(const Mat& matrix);
/// 手部等局部姿态沿最短弧插值，权重 0、1 分别保留 a、b。眼球另用双轴插值。
Mat Mix(const Mat& a, const Mat& b, float weight);
/// 主动作 Cross 和 Freeze 使用 454160 路径。t 表示新姿态比例，外部决定是否允许外推。
Mat CrossRotation(const Mat& a, const Mat& b, float t);

/// 第一遍保存 CMN 解出的局部角，动作混合后第二遍绑定角色。平移单位为米。
struct Pose {
  Matrices local, world;
  std::array<Vec, 185> translations{};
  /// 初始局部矩阵和累计矩阵均为单位矩阵。
  Pose();
  /// 解主动作及 IK。reach_cap 是相对两段总长的比例，≤ 1e-4 时只按骨长约束。
  void Primary(const Skeleton& bank, const Values& values, float reach_cap = 0);
  /// 在局部空间混入旧姿态。weight 表示旧层贡献，链首需先合成基座旋转。
  void Blend(const Skeleton& bank, const Pose& prior, float weight);
  /// 用目标骨架重建全部节点并求辅助骨，保留第一遍 IK 的局部解。
  void Rebuild(const Skeleton& target);
  /// 重建控制编号半开区间 [first,end)，调用前其父级必须已更新。
  void Rebuild(const Skeleton& target, int first, int end);

 private:
  /// 将 CMN 目标换到链根局部，按控制类型求指向或两段转角。
  void SolveChain(const Skeleton&, const Control&, Vec goal, float reach_cap);
  /// 沿局部 +X 应用骨长，把链首旋转、铰链和端点写入累计矩阵。
  void Advance(const Skeleton&, const Control&);
  /// 基于已重建父级、局部角和参考节点计算辅助旋转。
  Mat Derived(int control, const Mat& frame) const;
};

/// 单眼的局部限角，X 为俯仰、Y 为偏航，单位为弧度。两眼的偏航范围不一定对称。
struct EyeLimits {
  Vec min{}, max{};
  /// 在眼球父空间解相机方向，两项倍率分别影响负、正俯仰及对应限角。
  /// 未知角色所选配置时保留 2F2CFC 的单位倍率。调用前须有合法的限角区间。
  Mat Aim(Vec direction, float negative_gain = 1,
          float positive_gain = 1) const;
};

/// 局部覆盖分三步。先改局部姿态，重建后求目线，最后处理眼部遮挡与手部缩放。
class PartialTracks {
 public:
  /// 按演出位置筛选 DSC 并读取 ROM 公共姿态，离线求值的眨眼轨在此预排。
  PartialTracks(Library& library, const Rom& rom, const Song& song,
                const ChartTimeline& tl, int slot, const std::string& character,
                const Skeleton& bank);
  /// 释放本角色独有的局部轨和相机数据。
  ~PartialTracks();

  /// 只影响本拍之后收到的口型命令。seconds 以 MUSIC_PLAY 为零。
  void SetSinging(double seconds, bool enabled);
  /// 跳转、重试时清除判定产生的口型分支和自动眨眼的实播历史。
  void ResetSinging();

  /// blink 是双眼闭合量，covered 是按眼睑实际间距估算的左右眼遮挡量，范围均为 0..1。
  struct EyeState {
    float blink;
    bool has_lids;
    std::array<float, 2> covered{};
  };

  /// seconds 为歌曲秒数，frame 为主动作局部帧。正的 merged_ratio 推进实播眨眼，
  /// 历史求值和单点定位使用默认值，不改变主时钟。
  EyeState Apply(Pose& pose, const Skeleton& bank, const Values& values,
                 double seconds, const Clip& clip, double frame,
                 float merged_ratio = 0.f) const;
  /// 左右眼相对各自父节点的局部旋转，独立于角色在舞台上的放置。
  using EyeRotations = std::array<Mat, 2>;

  /// 只记录 23 的头部跟随量。相机位置为演员空间米，两个角为弧度。
  /// 越界后的恢复角度比拒绝角度小，不能仅由当前姿态反算此状态。
  struct HeadState {
    Vec camera{};
    float yaw{}, pitch{};
    bool rejected{};
  };

  /// 4530E2 的眼球过渡按角色求值次数推进，头部仍按 60 Hz 时间步长推进。
  /// 仅连续播放持有该状态，插值和预演不向这里写入历史。
  struct EyePhase {
    std::optional<double> seconds;
    double elapsed{};
    bool transitioning{};
  };

  /// 有效头部跟随区间包含启停过渡。无 p3 的视线事件不建立头部历史。
  std::optional<double> HeadStart(double seconds) const;
  /// 返回需要历史滤波的稳定跟随区间起点（歌曲秒）。启停过渡和编辑镜头预设不滤波。
  std::optional<double> HistoryStart(const ChartTimeline& tl,
                                     double seconds) const;
  /// to_world 将角色骨架映射到舞台。先应用头部再求眼球，step 为经过的 60 Hz 帧数。
  /// 相机缺失、越界、未开启或淡出结束时不覆盖眼球。
  /// 目线滤波历史不借用主镜头时钟，避免将本次派发相位写入历史缓存。
  std::optional<EyeRotations> CameraRotations(
      Pose&, const Skeleton&, const ChartTimeline&, double seconds,
      const Mat& to_world, HeadState& head, float step,
      const EditCameraClock* camera_clock = nullptr,
      EyePhase* phase = nullptr) const;
  /// 在局部坐标混合连续两次采样，step 为本次经过的 60 Hz 帧数。
  static EyeRotations FilterEyes(const EyeRotations& prior,
                                 const EyeRotations& target, float step);
  /// 提交已求得的眼球旋转，重算相应眼球及高光，保持头部和其他节点不变。
  static void ApplyEyes(Pose&, const Skeleton&, const EyeRotations&);
  /// 在角色模型空间处理闭眼与手部缩放，必须先于 MOT 外层变换执行。
  void Finish(Matrices& world, const Matrices& rest, double seconds,
              EyeState state) const;

 private:
  struct Data;
  std::unique_ptr<Data> data_;
};

}  // namespace anydiva::mot

#endif  // ANYDIVA_SRC_ANIMATION_MOTION_INTERNAL_H_
