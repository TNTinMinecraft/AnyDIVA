#ifndef ANYDIVA_SRC_MEDIA_HITSOUND_H_
#define ANYDIVA_SRC_MEDIA_HITSOUND_H_

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "media/hit_selection.h"

namespace anydiva {

/// 演奏事件与原版音效表的字段对应。连滑区分开始、途经、成功和中断四种声音。
enum class HitCue {
  kButton,
  kSlide,
  kChainFirst,
  kChainSub,
  kChainSuccess,
  kChainFailure,
  kTouch,
  kMixLeft,
  kMixRight,
  kMixLoop,
  kMixEnd
};

// 菜单和演奏共用 ROM 属性与 DIVA 解码。解码结果只持有样本，不借用 FARC 缓冲区。
namespace hit_internal {
inline constexpr int kSampleRate = 44100;

struct Sample {
  std::shared_ptr<const std::vector<std::int16_t>> pcm;
  float gain = 1;
  bool signal{};
  std::size_t loop_begin{}, loop_end{};
  std::size_t release_frames{};
};

struct Property {
  std::string name, file;
  float gain;
  int loop_start = -1, loop_end = -1;
  float release_ms{};
};

/// 合并 property.txt 中的包级与条目音量。文件名仅作为包内成员查找。
std::vector<Property> Properties(std::span<const std::uint8_t> data);
/// 解码 4 位差分样本到 44.1 kHz 交错立体声，非法头或截断时返回空样本。
Sample DecodeDiva(std::span<const std::uint8_t> data);
/// 从表中选择第 3 组试听音。连滑和触摸使用专用演示音，非对局中的实时循环。
Sample Preview(const std::filesystem::path& root, int category, int id, int pv,
               std::string_view difficulty);
}  // namespace hit_internal

/// 使用独立设备混音，不改歌曲时钟。缺少音效包或设备时仍可继续演奏。
class HitSound {
 public:
  /// difficulty 使用 Chart::label，silent 只允许离线推进，不启动音频设备。
  explicit HitSound(const std::filesystem::path& root, int pv = 0,
                    const HitSelection& selection = {},
                    std::string_view difficulty = {},
                    bool silent = false) noexcept;
  ~HitSound();
  HitSound(const HitSound&) = delete;
  HitSound& operator=(const HitSound&) = delete;
  /// 触发已解码的音效，无文件访问。连滑收尾会停止持续音。
  void Tap(HitCue cue = HitCue::kButton) noexcept;
  /// 仅在结算页有经验增长时准备音频。按本局是否升级、是否达到满级选择一次性音乐。
  /// 两项音量分别对应系统音效和背景音乐，不受按键音开关影响。
  void PrepareRank(bool will_level, bool will_max, float sfx_volume = 1.f,
                   float music_volume = 1.f) noexcept;
  /// 只在计数实际增长时传入 growing。首个非负特效帧触发升级，重复绘制不重播。
  void UpdateRank(bool growing, float effect_frame) noexcept;
  /// 离开结算页时立即停止增长声、提示和音乐，不影响普通打击音。
  void ResetRank() noexcept;
  /// 暂停、跳转或重试时立即清除全部正在播放的声音。
  void Stop() noexcept;
  /// 仅静音实例可用。按 44.1 kHz 双声道交错样本推进同一混音器。
  bool MixOffline(std::span<std::int16_t> stereo) noexcept;
  /// 当前打击音流绑定的逻辑设备编号，离线或无输出时为零。
  std::uint32_t DeviceId() const noexcept;
  /// 仅响应当前设备的移除通知，在释放 PCM 前等待设备回调结束。
  bool DeviceRemoved(std::uint32_t id) noexcept;
  /// 修改所有活动与后续按键声部的音量，限制为 0 到 1，忽略非有限输入。
  void SetVolume(float volume) noexcept;

 private:
  struct State;
  std::unique_ptr<State> state_;
};

}  // namespace anydiva

#endif  // ANYDIVA_SRC_MEDIA_HITSOUND_H_
