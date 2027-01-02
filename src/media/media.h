#ifndef ANYDIVA_SRC_MEDIA_MEDIA_H_
#define ANYDIVA_SRC_MEDIA_MEDIA_H_

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <vector>

#include "media/audio_clock.h"

struct SDL_AudioStream;

namespace anydiva {
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;
struct Song;
struct ShowEffects;
class ChartTimeline;
class AssetInput;

/// 演出音轨拥有解码后的立体声样本和一个可选的 SDL 输出。设备不可用时改用单调时钟。
class Audio {
  std::vector<int16_t> pcm_;
  // 只有选择「失误不发声」且资源确实包含独立后声道时才保留纯伴奏。
  std::vector<int16_t> backing_;
  std::atomic<bool> singing_{true};
  std::atomic<int64_t> rendered_frame_{};
  float vocal_gain_ = 1.f;
  /// 在 SDL 的立体声回调内淡入淡出歌声，不清空队列、不改变伴奏时钟。
  void RenderSong(std::span<int16_t> output) noexcept;
  SDL_AudioStream* stream_{};
  uint32_t device_{};
  struct OutputWatch;
  std::atomic_bool disconnected_{};
  mutable std::atomic_bool format_changed_{true};
  mutable AudioOutputTiming output_timing_{};
  void CloseOutput() noexcept;
  int rate_{};
  double origin_{}, paused_time_{};
  mutable double last_cursor_{};
  mutable Clock::time_point last_tick_;
  bool playing_{}, mixed_{};
  float volume_ = 1.f;
  Clock::time_point start_;
  /// 播放时读取设备队列或单调时钟，返回相对曲首的秒数。
  double Cursor() const;
  double DeviceCursor() const;
  /// 仅在设备已暂停时调用。SDL 借用音轨或静音块至清队列或销毁流。
  void Queue(std::span<const int16_t> samples) const;
  /// 先冻结设备再读取游标，仅重排当前位置之后的样本。失败时从该游标继续静音计时。
  void RefreshQueue() noexcept;
  // 离线回归只核对缓冲区归属和分支状态，不将 PCM 暴露为运行时公共接口。
  friend struct AudioMixProbe;

 public:
  /// 同步解码 OGG，初始暂停。silent 跳过设备，cancel 仅在构造期间借用，取消或解码失败会抛异常。
  /// 仅 MV 传入 minimum_seconds。split_vocals 仅供需要失误反馈的演奏模式使用。
  explicit Audio(const fs::path& path, bool silent = false,
                 const std::atomic_bool* cancel = nullptr,
                 double minimum_seconds = 0., bool split_vocals = false);
  /// 关闭本音轨独占的输出设备并丢弃剩余队列。
  ~Audio();
  Audio(const Audio&) = delete;
  Audio& operator=(const Audio&) = delete;

  /// 音轨长度，单位为秒，含 MV 的静音尾段，不含开局倒计时。
  double Duration() const { return pcm_.size() / (2.0 * rate_); }

  /// 播放时刻相对曲首的秒数，倒计时为负，暂停后冻结。
  double Time() const;

  /// 原始 SDL 输出游标，未经过帧间插值。诊断时设备丢失必须中止，不能回退到墙钟。
  double OutputPosition() const;
  int SampleRate() const { return rate_; }

  /// 当前物理输出的采样率和每块帧数。仅在打开、热插拔或格式变化后查询 SDL。
  AudioOutputTiming OutputTiming() const noexcept;

  /// 暂停状态独立于设备是否存在。
  bool Paused() const { return !playing_; }

  /// 是否持有物理输出，不受音量或暂停状态影响。
  bool Audible() const { return device_ != 0; }

  /// SDL 设备实例 ID，静音或已断开时为零。
  uint32_t DeviceId() const noexcept { return device_; }

  /// 检查逻辑流绑定和移除事件，也适用于后台装载结束后才交给主线程的音轨。
  bool DeviceAvailable() const noexcept;

  /// 仅当 id 匹配时释放设备，并从当前时刻转用单调时钟。
  bool DeviceRemoved(uint32_t id) noexcept;
  /// 将音量限制在 [0,1]，不重排整曲。失败时从当前进度继续静音计时。
  void SetVolume(float volume) noexcept;

  /// 后声道静音、非四声道或无法确认分轨时保持完整混音。
  bool HasBacking() const { return !backing_.empty(); }

  /// 只更新本次演奏的人声目标增益，下一次音频回调开始平滑过渡。
  void SetSinging(bool enabled) noexcept {
    singing_.store(enabled, std::memory_order_relaxed);
  }

  /// 按秒跳转并保持暂停状态。最多提前 30 秒，非有限值或排队失败会抛异常。
  void Seek(double seconds);
  /// 暂停或继续，相同状态的重复请求不会重置时钟。
  void Pause(bool pause);
  /// 将当前 DSC 分支的音效混入源样本，返回本次混入数。已有混音时返回零。
  int MixEffects(const Song&, const ChartTimeline&, const ShowEffects&);
  /// 主线程接管已预混的同曲分支。standby 必须独立、无输出设备、已暂停，且采样率和样本数一致。
  /// 只交换 PCM 与混音标记，两套时钟、音量及设备各归原主。重试时可用同一对象换回普通分支。
  /// 输入不兼容返回 false 并保持原状；设备故障时已完成交换，返回 true 并按原位置静音接续。
  bool SwitchMix(Audio& standby) noexcept;
};

/// USM 仅保留通道 0 的 VP9 包索引。解码线程独占解码器，调用线程通过 sample() 取帧。
class Movie {
  struct Packet {
    uint64_t offset;
    uint32_t size;
    bool key;
    double seconds;  // 相对首个展示时间戳的秒数，仅非连续帧号需要查表。
  };

  // 建索引后移交唯一的解码线程。定位时先等待旧线程退出，再重新使用同一游标。
  std::unique_ptr<AssetInput> source_;
  std::vector<Packet> packets_;
  double fps_{};  // 等间隔时为精确有理帧率，其他情况为总帧数除以展示时长。
  const bool planar_;
  bool indexed_clock_ = true;
  struct Stream;
  std::unique_ptr<Stream> stream_;

 public:
  /// 图像尺寸为像素，帧号从零开始。仅当 sample() 成功时帧号对应可用像素。
  int width{}, height{}, frame = -1;
  /// 默认输出 RGBA。I420 按 Y、U、V 紧密排列，色度宽高分别向上取半。
  std::vector<uint8_t> pixels;
  /// YUV 转 RGB 的有符号系数依次为 R·V、G·U、G·V、B·U，已计入色度范围缩放。
  std::array<float, 4> chroma{};
  /// 为假时亮度按 (Y−16/255)×255/219 展开，色度均需减去 128/255。
  bool full_range{};
  /// 同步校验 USM/IVF 包长度、时间戳及首帧，格式异常时抛出错误。像素按需解码。
  explicit Movie(const fs::path& path, bool i420 = false);
  /// 停止并等待解码线程，确保其借用的源流和包索引仍然有效。
  ~Movie();
  /// seconds 是视频局部秒数。wait 等待目标帧，否则可返回上一个有效帧。越界或尚无画面返回 false。
  /// 解码错误或阻塞等待超时会抛异常，调用方可停用该视频层。
  /// cut_delay 仅供背景视频使用，表示距 DSC 同步切镜的秒数。零值始终按原帧率取样。
  bool Sample(double seconds, bool wait, double cut_delay = 0.);

  /// 包含最后一帧展示区间的视频时长，单位为秒。
  double Duration() const { return packets_.size() / fps_; }
};
}  // namespace anydiva

#endif  // ANYDIVA_SRC_MEDIA_MEDIA_H_
