#ifndef ANYDIVA_SRC_RESOURCES_DSC_H_
#define ANYDIVA_SRC_RESOURCES_DSC_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace anydiva {

struct Song;
class EditCameraClock;

/// tick 是按文件顺序能派发到此处的最早刻度（每秒 100000），首个 TIME 前为空。
/// 原始 TIME 可早于上一条等待指令，审计与目标预扫通过 Args 读取原值。
struct DscCommand {
  int offset;  // 原始脚本中的字节偏移。
  std::optional<int> tick;
  int branch, op;

  /// 识别 END、TIME、PV_END 和分支控制指令。
  bool Control() const { return op == 0 || op == 1 || op == 32 || op == 65; }

  /// 控制指令和公共段对两分支都有效，其余指令只在对应分支执行。
  bool Enabled(int path) const {
    return Control() || branch == 0 || branch == path;
  }

  /// 返回映射后的指令名。
  std::string_view Name() const;
  /// 返回调试窗口使用的中文指令含义。
  std::string_view Meaning() const;
};

/// 已解码的脚本。命令保留原始文件偏移，参数由脚本持有的 32 位字数组提供。
class DscScript {
 public:
  std::string name, version;
  std::vector<DscCommand> commands;
  bool modern = false, has_alternates = false;

  /// 从文件读取并解码脚本，拒绝超限或截断的输入。
  static DscScript Load(const std::filesystem::path& path);
  /// 读取并校验文件长度。审计使用同一个缓冲区计算原始摘要和解码事件。
  static std::vector<std::uint8_t> ReadBytes(const std::filesystem::path& path);
  /// 按版本解析小端指令流，校验指令宽度和 END 边界，建立单调派发索引。
  static DscScript Decode(std::span<const std::uint8_t> bytes,
                          std::string name = "DSC");
  /// 返回本脚本内指令的参数视图，生命周期随脚本。
  std::span<const int> Args(const DscCommand& command) const;
  /// 读取分支的 MUSIC_PLAY 原点。1 为普通分支，2 为成功分支。
  int MusicTick(int branch) const;
  /// 将最早派发时刻换算到音频秒数，开场预演可为负值。
  double AudioTime(const DscCommand& command, int branch) const;
  /// 查找给定音频时刻最后一条生效的指令，尚未开始时返回 −1。
  int LastAt(double audio_seconds, int branch) const;

 private:
  std::vector<int> words_;
  std::array<int, 2> music_{};
};

struct DscVector {
  float x{}, y{}, z{};
};

struct FieldCue {
  double time;
  int index;
  int offset{};  ///< 与同刻 TOON 竞争时按脚本字节偏移排序。
};

struct LyricCue {
  double time;
  int id;
  // 仅 EDIT_LYRIC 保留原值。主播放以毫秒解释，定位预扫以 60 Hz 帧数解释。
  std::optional<int> duration{};
};

/// 每个播放器独立保存已派发歌词的截止时刻。Q+0 是运行参数中的模式，区别于选曲菜单编号。
class LyricClock {
 public:
  /// 首帧、回退或 Reset 后按时间定位处理。以后仅在跨过新指令时重设截止时间。
  void Advance(std::span<const LyricCue> track, double seconds, int mode);

  /// 跳转和换谱时清除派发状态，暂停和临时隐藏字幕时保留。
  void Reset() { *this = {}; }

  /// 负键表示清空，查不到文本时也不沿用上句。
  int Key() const { return key_; }

  /// 音轨原点以来的纳秒数，普通 LYRIC 不设置截止时刻。
  std::optional<std::int64_t> Deadline() const { return deadline_; }

 private:
  std::optional<double> last_;
  std::size_t count_{};
  int key_ = -1;
  std::optional<std::int64_t> deadline_;
};

/// play 表示 MOVIE_PLAY。cut 存在时是 MOVIE_CUT_CHG 的原槽号，其余为 MOVIE_DISP。
struct MovieCue {
  double time;
  bool play;
  int value;
  std::optional<int> cut{};
};

/// 双槽独立计时。当前原始编号与实际访问槽可能不同，非法编号的访问器回退至槽零。
struct MovieSlots {
  struct Slot {
    double seconds{};
    int display{};
    bool running{};
    bool update_only{};  ///< 102 的模式 2 只确认参与更新，不擅自绑定舞台屏幕。
  };

  std::array<Slot, 2> slots{};
  int selected{};
};

/// 物理解算倍率持有值副本，角色载入时可仅复制自己所在槽的事件，避免保存时间轴引用。
struct OsageStepCue {
  double time;
  int slot;
  float scale;  ///< 负值撤销覆盖，零保留零倍率。混合采样仍可强制整步。
};

/// OSAGE_MV_CCL 以歌曲秒数为时间轴，后两项分别控制头发组和外衣组的位移跟随。
struct OsageFollowCue {
  double time;
  int slot;
  float hair, outer;
};

/// 编辑谱面的独立 AET 动画。负 id 表示停止；index 始终保留原始参数供诊断。
struct EditEffectCue {
  double time{};
  int index = -1, id = -1;
  bool low{}, loop{};
  double frame{}, speed = 1.;
  /// 以 60 Hz 从音频秒数复算局部帧，lastFrame 是末个可显示的相对帧号。
  double FrameAt(double seconds, double last_frame) const;
};

/// 单个演出位置的一段动作。起始帧、千分比进度和播放倍率分别保存。
struct MotionCue {
  double time;
  int performer, index;
  float rate, frame{};
  int start_permille{}, transition{};
  double blend_seconds{};
  int previous = -1;  // 指向 motions 的下标，复制或移动时间轴后仍有效。
  /// SET_PLAYDATA 到 SET_MOTION 的脚本时间差换算出的帧，不随播放倍率或采样延迟推进。
  /// 编辑谱面和没有原始时间戳的构造样本保留 -1。
  int lookup_frame = -1;
  /// 从 SET_PLAYDATA 到当前指令的原始纳秒差，-1 表示没有可用的起点。
  /// 保留整型时间，避免从已舍入的 frame 反算出错误的动作起始时刻。
  std::int64_t playdata_ns = -1;
  /// 77、91 对当前动作实例打开循环，不能污染同一片段的其它播放请求。
  bool loop = false;
  /// 27、77、91 的原始提交允许续播。隐藏期暂存 27 不得以显示时间重算此位。
  bool resume_edit = false;
  /// 只有存在前一动作且尚在过渡区间时才参与混合。
  bool Blending(double seconds) const;
  /// 正向越过循环终点时保留超出的局部帧。未绑定动作或单帧片段不取余。
  static double LoopFrame(double frame, int frames);
  /// 按 60 Hz 计算浮点帧。编辑循环以首尾重合的末帧为右开边界。
  double FrameAt(double seconds, int frames) const;
  /// 取用于装备参数检索的动作起始帧。按进度指定的编辑动作没有绝对帧键，返回 -1。
  int SkinFrame() const;
};

/// 数据镜头事件。frame 是 A3DA 片段内的帧号，offset 用于同帧指令排序。
struct CameraCue {
  double time;
  int index, offset;
  float frame;
};

/// 编辑镜头的三个挂点按演出槽独立存放，演员不可用时回退到脚本的注视点。
struct CameraTargets {
  std::array<std::array<std::optional<DscVector>, 3>, 6> actors{};
  /// 参数 0、1 和其余值分别请求原版挂点 4、1、0。
  std::optional<DscVector> Lookup(int slot, int point) const;
};

/// 脚本编辑镜头的世界坐标、弧度制垂直视场角与近裁面。
struct DscCamera {
  DscVector eye, target, up;
  float fov = .5631706f, near_plane = .05f;
};

/// 起止视点及插值控制。orbit 决定沿球面或直线移动。
struct EditCamera {
  double time, duration;
  DscVector eye, target, up, to_eye, to_target, to_up;
  float pivot, speed;
  bool orbit;
  int offset, follow, follow_point;
  /// 结合归一化时间、转折点和速度计算镜头插值权重。
  float Weight(double seconds) const;
};

/// 角色的世界坐标、弧度制朝向和可见性，time 指最后一次影响该姿态的指令时间。
struct Placement {
  double time;
  int performer;
  float x, y, z, yaw;
  bool visible;
};

struct FaceCue {
  double time;
  int performer, command, index, milliseconds, weight, secondary;

  /// 编辑表情先换算为 60 Hz 帧，编辑口型先换算为秒。保留原始单精度运算顺序。
  double BlendSeconds() const {
    if (command == 18 || command == 78)
      return (milliseconds * 0.06000000238418579f) / 60.;
    if (command == 80)
      return (milliseconds * .001f * 60.f) / 60.;
    return milliseconds * .001;
  }
};

/// EDIT_BLUSH 使用的面部装备。id 是 DSC 索引，suffix 是角色 ITM000 包中的静态物件名后缀。
struct EditBlushPart {
  int id;
  std::string_view suffix;
};

struct HandCue {
  double time;
  int performer, side, index, milliseconds, weight;
};

struct HandItem {
  double time;
  int performer, side, index;
};

struct HandScale {
  double time;
  int performer, side, scale;
};

struct ItemAnimation {
  double time;
  int performer, animation, mode, state;
  /// 依据原指令的分支门预扫。公共段可能看见未选分支的追帧边界。
  std::optional<double> next_sync;
};

struct ItemAttachment {
  double time;
  int performer, animation, state;
};

/// 独立乐器轨的原序事件。44 仅同步显隐，76 切换动画并锁存当时的动作相位。
/// motion_count 排除文件中排在本条之后、却与本条同刻的动作。
struct InstrumentCue {
  double time;
  int performer, index;
  float rate;
  bool visible;
  std::size_t motion_count;
  bool display_only = false;
};

struct SizeCue {
  double time;
  int performer, mode;
};

struct CaptureCue {
  double time;
  int slot;
};

/// MAN_CAP 挡住的是下一条 TIME。同一 TIME 组内可以连拍，槽位无效也会设屏障。
struct CaptureBoundary {
  double time;
  double next_time;
};

/// 每次主视口提交只推进一次脚本。重播和显式定位不消费之前积压的拍照指令。
class CaptureClock {
 public:
  void Reset() noexcept { *this = {}; }

  /// 返回当前可见的演出时刻。音频与谱面继续使用原始秒数。
  double Advance(std::span<const CaptureBoundary> boundaries, double seconds);

 private:
  std::optional<double> requested_;
  double visible_{};
  std::size_t next_{};
};

struct DofCue {
  double time;
  bool enabled;
  int id, frames;
};

struct MonitorCue {
  double time;
  bool on;
};

struct ToonCue {
  double time;
  int mode, index, value;
  int offset{};
};

/// 脚本的累积画面设置。未赋值的通道保留舞台或镜头参数。
struct DscVisual {
  struct Tone {
    DscVector scale, offset;
  };

  /// SCENE_FADE 与 FADE_MODE 共享后处理槽 1。场景颜色保留浮点精度，混合时再预乘。
  struct Fade {
    double start{}, duration{};
    float from{}, to{};
    DscVector rgb{};
    int mode{};  // 0 普通混合，1 乘色，2 加色。
    /// 以音频秒数采样未预乘的 RGBA。零时长立即采用终点强度。
    std::array<float, 4> Sample(double seconds) const;
  };

  std::optional<Fade> fade;
  std::optional<Tone> tone;
  std::optional<float> saturation;
  std::optional<std::array<float, 2>> pse;
  std::optional<int> chara, stage;
  std::optional<DscVector> chara_position, stage_position;
};

/// 按指定分支投影出的事件轨道，所有时间均相对于 MUSIC_PLAY，单位为秒。
/// routed 与原指令逐项对应，用于区分已分发和未处理的指令。
class ChartTimeline {
 public:
  DscScript script;
  int branch = 1;
  // music_start 是脚本绝对秒数，end_time 为首个 PV_END 或 END 相对 MUSIC_PLAY 的秒数。
  double music_start{}, end_time{};
  std::vector<bool> routed;
  std::vector<FieldCue> fields;
  std::vector<LyricCue> lyrics;
  std::vector<MovieCue> movies;
  std::vector<MotionCue> motions;
  std::vector<CameraCue> cameras;
  std::vector<EditCamera> edit_cameras;
  bool camera_follows{};  ///< 有挂点跟随时，隐藏角色图层仍要更新演员姿态。
  std::vector<Placement> placements;
  std::vector<FaceCue> faces;
  std::vector<HandCue> hands;
  std::vector<HandItem> hand_items;
  std::vector<HandScale> hand_scales;
  std::vector<ItemAnimation> item_animations;
  std::vector<ItemAttachment> item_attachments;
  std::vector<InstrumentCue> instruments;
  std::vector<SizeCue> sizes;
  std::vector<CaptureCue> captures;
  std::vector<CaptureBoundary> capture_boundaries;
  std::vector<DofCue> dof;
  std::vector<MonitorCue> monitors;
  std::vector<ToonCue> toon;
  std::vector<OsageStepCue> osage_steps;
  std::vector<OsageFollowCue> osage_follow;

  /// 读取原始 DSC 后按指定分支建立可随机定位的时间轴。
  static ChartTimeline Load(const std::filesystem::path& path, int branch = 1,
                            std::optional<int> edit_mode = std::nullopt);
  /// 按脚本顺序合并公共段与指定分支，保留同帧事件的先后顺序。
  static ChartTimeline Project(DscScript script, int branch = 1,
                               std::optional<int> edit_mode = std::nullopt);
  /// 按源顺序恢复视频时钟与显示模式。未装载的槽不启动，显示门关闭时仍保留时钟。
  MovieSlots MovieSlotsAt(double seconds, std::array<bool, 2> loaded,
                          bool allow_display = true) const;
  /// 返回视频累计播放秒数及显示模式。暂停不累计，隐藏画面不改变播放时钟。
  std::pair<double, int> MovieAt(double seconds) const;
  /// 背景视频距下一次同帧重申显示与切镜的秒数。非临界区、换模式或重启视频时为零。
  double MovieCutDelay(double seconds) const;
  /// 绑定当前难度的效果表，返回自持有的画面轨道。未知索引停止上一效果并保留诊断值。
  std::vector<EditEffectCue> EditEffects(const Song& song) const;
  /// 无三维后处理时将场景渐变量化为 ARGB，完全透明时返回零。
  std::uint32_t Fade(double seconds) const;
  /// 终场白幕或黑幕独立于场景调色，按 60 Hz 采样全屏叠加层的 ARGB。
  std::uint32_t EndFadeAt(double seconds) const;
  /// MV 结束秒数。演出结束前已启动的终场淡出可延续至最后一个有效帧。
  /// 没有正时长时返回零，由调用方回退到解码音轨时长。
  double PlaybackEnd() const;
  /// 返回最后生效的 TOON 指令。
  std::optional<ToonCue> ToonAt(double seconds) const;
  /// 返回已累积的画面状态。首个有效灯光场次按 fields 的顺序从 1 计数，0 表示保留完整脚本历史。
  /// 只有灯光覆盖受此边界约束，场景渐变、色调和曝光仍沿用各自的时间轴。
  DscVisual VisualAt(double seconds, std::size_t first_light_field = 0) const;
  /// 按指令偏移比较编辑镜头与数据镜头的优先级。
  bool UsesEdit(double seconds, const CameraCue* data) const;
  /// 采样编辑镜头。无镜头或视线长度为零时返回空值。
  std::optional<DscCamera> CameraAt(
      double seconds, const EditCameraClock* clock = nullptr,
      const CameraTargets* targets = nullptr) const;
  /// 以当前镜头指令覆盖近裁面和有效视场角。
  void ApplyLens(double seconds, float& near_plane, float& fov) const;
  /// 合并位移、旋转、移动插值和显隐事件。物理挂点使用此运动根。
  std::optional<Placement> MotionPlacement(
      int performer, double seconds,
      const EditCameraClock* clock = nullptr) const;
  /// 在运动根上叠加 CHARA_POS_ADJUST 的显示偏移，供镜头、装备和渲染使用。
  std::optional<Placement> Place(int performer, double seconds,
                                 const EditCameraClock* clock = nullptr) const;
  /// 60 号指令控制显示缩放中心。未写入时保留角色原有的支点和分轴行为。
  std::optional<bool> HeightAdjustment(int performer, double seconds) const;
  /// 返回指定角色的风力倍率，默认 1。
  float WindScale(int performer, double seconds) const;
  /// 返回槽 0…5 在音频秒数 seconds 的物理步长倍率，缺省为 1。同帧末条优先。
  float OsageStep(int performer, double seconds) const;
  /// 收集可能存在离散换位的 60 Hz 右端时刻。场次或动作指令本身不能触发物理重置。
  std::vector<int> PoseBoundaries(int performer) const;
  /// 控制角色是否使用第 5 号灯的亮度映射，默认开启。未设置灯光时不会额外染色。
  bool CharaColorEnabled(int performer, double seconds) const;
  /// 最近一次明确指定颜色开关的脚本时间，用于对齐外部镜头控制器的同槽操作。
  std::optional<double> CharaColorTime(int performer, double seconds) const;
  /// 读取指定角色的装备湿润度，缺省干燥。返回值限制在 [0,1]，不影响独立场景或道具。
  float ClothWet(int performer, double seconds) const;
  /// 返回当前面部装备编号，0 表示卸下。PARTS_DISP 对运行时位置 8 的显隐另行采样。
  int EditBlush(int performer, double seconds) const;
  /// 列出当前分支中该演员需要的面部装备。相同编号仅出现一次，同帧被覆盖的编号不载入。
  std::vector<EditBlushPart> EditBlushParts(int performer) const;
  /// 角色装备和编辑场景两层都允许时才投影。未设置的开关默认开启，两层互不覆盖。
  bool CastsShadow(int performer, double seconds) const;
  /// 未能确定运行时位置的服装网格仅使用 PARTS_DISP(31) 的批量开关。道具不读取此值。
  bool CostumeVisible(int performer, double seconds) const;
  /// 合并单件与批量开关。runtime_part 是 0…30 的运行时位置，不能传入服装表的 sub_id。
  bool PartVisible(int performer, int runtime_part, double seconds) const;
  /// 按角色槽采样身体透明度，缺省完全不透明。
  float ActorAlpha(int performer, double seconds) const;
  /// 按角色槽采样道具透明度，独立于身体轨道。
  float ItemAlpha(int performer, double seconds) const;
  /// 97 只控制第一个自动捕获组的写入，不改变手动拍照或舞台电视的状态。
  bool AutoCaptureAt(double seconds) const;

 private:
  friend class DscAlphaClock;
  friend class EditCameraClock;

  struct Lens {
    double time;
    float near_plane, fov;
  };

  struct EndFade {
    double time;
    int frames;
    bool white;
  };

  struct VisualKey {
    double time{};
    DscVisual state;

    // 在指令执行时记录已经过的 CHANGE_FIELD 数量。预设颜色和位置可能在不同场次改写。
    struct LightOrigin {
      std::size_t preset{}, position{};
    };

    LightOrigin chara, stage;
  };

  struct Move {
    double time;
    int slot;
    double duration;
    DscVector from, to;
    float from_degrees, to_degrees;  ///< 插值完成后再量化到演员的 16 位角度。
  };

  struct AlphaCue {
    double time;
    int slot;
    float from, to;
    int steps, mode;
  };

  // SHADOW_CAST 属于单个演员，EDIT_SHADOW 属于两组阴影图。按时间保存完整状态便于倒跳。
  struct ShadowCue {
    double time;
    std::array<bool, 6> actor_off{};
    std::array<bool, 2> group_off{};
  };

  // 31 操作 1…30 号位置。另存批量开关，未知位置的网格不受单件指令影响。
  struct PartsCue {
    double time;
    std::array<std::uint32_t, 6> hidden{};
    std::array<bool, 6> costume_off{};
  };

  // 6 个演员各自保存一个面部装备编号，同一时刻只保留最终状态。
  struct BlushCue {
    double time;
    std::array<std::uint8_t, 6> ids{};
  };

  template <class T>
  struct Key {
    double time;
    int slot;
    T value;
  };

  std::vector<Key<DscVector>> positions_, adjustments_;
  std::vector<Key<float>> rotations_, winds_, wetness_;
  std::vector<Key<bool>> visibility_, chara_colors_;
  std::vector<Key<bool>> height_adjustments_;
  std::vector<ShadowCue> shadows_;
  std::vector<PartsCue> parts_;
  std::vector<BlushCue> blushes_;
  std::vector<AlphaCue> actors_, items_;
  std::vector<Move> moves_;
  std::vector<Lens> lenses_;
  std::vector<EndFade> end_fades_;
  std::vector<VisualKey> visual_;
  /// 以 60 Hz 帧数插值透明度，零帧过渡直接使用终值。
  static float Opacity(const std::vector<AlphaCue>& track, int slot,
                       double seconds);
  /// 2691C0 / 269200 重发指令时保留上一次完整过渡提交的目标。
  static float OpacityOrigin(const std::vector<AlphaCue>& track, int slot,
                             double seconds);
  /// 在原始指令时刻更新一层开关。同帧操作按脚本顺序合并，不生成重复快照。
  void SetShadow(double time, int performer, bool edit_group, bool enabled);
  /// 合并 PARTS_DISP。演员或位置越界时忽略写入并返回 false，供调试器区分。
  bool SetPartVisible(double time, int performer, int runtime_part,
                      bool visible);
  /// 向当前演员写入 EDIT_BLUSH。编号越界等同卸下，演员槽无效时保留未分派诊断。
  bool SetEditBlush(double time, int performer, int id);
};

/// 96 与 101 共用的装备显示状态。mode 只选择绘制组，不是材质混合因子。
struct DscAlpha {
  float value = 1.f;
  int mode{};
};

/// 角色、道具各自占用六个过渡槽。主视口推进，取景和演员线程仅读结果。
class DscAlphaClock {
 public:
  void Reset() noexcept { *this = {}; }

  /// step 是 2B7370 的基础步长 G，不借用合并物理倍率。无历史时按名义 60 Hz 定位。
  void Advance(const ChartTimeline& timeline, double seconds, float step = 1.f);
  DscAlpha Actor(int slot) const;
  DscAlpha Item(int slot) const;

 private:
  struct Slot {
    DscAlpha output;
    float from = 1.f;
    float to = 1.f;
    float progress = -1.f;
    float total{};
  };

  struct Track {
    std::array<Slot, 6> slots{};
    std::size_t next{};
  };

  static void Update(Track& state,
                     const std::vector<ChartTimeline::AlphaCue>& commands,
                     double seconds, float step, bool seek);
  Track actors_, items_;
  std::optional<double> last_;
};

/// 脚本写入的原始渲染参数。npr_type 与玩家选择的全局画风独立。
struct DscRenderState {
  int field{};  ///< 正数是原始场表索引，0 表示尚未切场或已清场。
  int npr_type{};
  bool shadow_off{};
  float toon_gain{1.f};
  bool camera_blur{};
  bool
      stage_hidden{};  ///< 明确清场或仅有背景精灵时，禁止沿用上一场的三维舞台。
};

/// 场表与 TOON 共用写入入口。加载时合并，播放和跳转只读最终快照。
class DscRenderTrack {
 public:
  /// song 应为当前难度的场表。构造后不持有曲目和时间轴的引用。
  DscRenderTrack(const Song& song, const ChartTimeline& timeline);
  /// 按相对 MUSIC_PLAY 的秒数采样。首条写入之前使用脚本初值。
  DscRenderState Sample(double seconds) const;

 private:
  struct Key {
    double time;
    DscRenderState state;
  };

  std::vector<Key> keys_;
};

}  // namespace anydiva

#endif  // ANYDIVA_SRC_RESOURCES_DSC_H_
