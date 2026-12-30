#ifndef ANYDIVA_SRC_PLAYER_SHOW_LOAD_H_
#define ANYDIVA_SRC_PLAYER_SHOW_LOAD_H_

#include <atomic>
#include <chrono>
#include <fstream>
#include <iomanip>
#include <mutex>
#include <sstream>
#include <stdexcept>

#include "app/load_cancel.h"
#include "menu/library.h"
#include "resources/asset_io.h"

namespace anydiva {
/// 每次载入独占请求编号和取消标记。前台只观察不可变的描述与原子进度，资源留在工作线程。
struct ShowLoad {
  enum Phase {
    kCheck,
    kScript,
    kHud,
    kScene,
    kSound,
    kMovie,
    kStage,
    kGraphics,
    kEffects,
    kCast,
    kMips,
    kUpload,
    kFirstFrame,
    kComplete
  };

  static constexpr const char* kNames[] = {
      "检查资源",     "读取谱面",       "载入演奏界面", "解析灯光和镜头",
      "解码音频",     "准备视频",       "预载舞台",     "载入图层",
      "混合演出音效", "准备角色和物理", "生成纹理缩图", "上传舞台和角色",
      "准备首帧",     "资源就绪"};
  const uint64_t id;
  const int pv;
  const std::string title;
  const std::string chart;
  const std::filesystem::path log_path;
  const Clock::time_point started = Clock::now();
  std::atomic<Phase> phase{kCheck};
  std::atomic<bool> cancelled{};

  /// 统一将本机路径编码为 UTF-8，供 ImGui 与诊断日志显示非 ASCII 目录。
  static std::string PathText(const std::filesystem::path& file) {
    auto s = file.u8string();
    return {reinterpret_cast<const char*>(s.data()), s.size()};
  }

  /// 在启动工作线程前固定曲目、谱面和日志路径，检查模式独立写入输出目录。
  ShowLoad(uint64_t number, const Request& req, const Options& opts)
      : id(number),
        pv(req.song.id),
        title(req.song.title),
        chart(req.song.Choose() ? req.song.Choose()->label : "-"),
        log_path(opts.check ? opts.output / "load.log"
                            : opts.DataDirectory() / "AnyDIVA.log") {
    Log("request",
        "mode=" + std::to_string(int(req.mode)) + " branch=" +
            std::to_string(req.branch.value_or(opts.branch)) + " dsc=" +
            (req.song.Choose() ? PathText(req.song.Choose()->path) : "-") +
            " ogg=" + PathText(req.song.audio_path));
  }

  /// 返回自请求创建以来的单调时钟秒数，不受系统时间校正影响。
  double Elapsed() const {
    return std::chrono::duration<double>(Clock::now() - started).count();
  }

  /// 串行追加完整记录，避免多个工作线程与取消操作交错写入。
  void Log(std::string_view event, std::string_view detail = {}) const {
    static std::mutex log_mutex;
    std::lock_guard guard(log_mutex);
    std::ofstream out(log_path, std::ios::app);
    out << "#" << id << " PV" << pv << " " << chart << " +" << std::fixed
        << std::setprecision(3) << Elapsed() << "s " << event << " "
        << kNames[phase.load()] << " " << detail << '\n';
  }

  /// 在一项资源工作开始前检查取消，保持最后一个已进入的阶段可供定位错误。
  void Checkpoint(Phase step) {
    if (cancelled.load())
      throw LoadCancelled{};
    phase = step;
    Log(step == kComplete ? "ready" : "loading");
  }

  /// 只发出取消请求，实际对象由等待 future 的主线程回收。重复调用只记录一次。
  void Cancel() {
    if (!cancelled.exchange(true))
      Log("cancel");
  }

  /// 在现有 ImGui 窗口中显示单次阶段快照，进度按阶段数估算。
  void Draw() {
    const auto current = phase.load();
    ImGui::Text("PV%03d    %s    #%llu", pv, chart.c_str(),
                (unsigned long long)id);
    ImGui::TextWrapped("%s", title.c_str());
    ImGui::Text("%s    %.2f s", kNames[current], Elapsed());
    ImGui::ProgressBar((float(current) + 1.f) / (kComplete + 1), {-1, 7}, "");
    if (ImGui::Button("取消  Esc"))
      Cancel();
  }
};

/// 检查当前模式的必需文件。混合舞台可在缺少视频时继续，纯视频曲目无法降级。
inline void CheckResources(const Request& req, const Options& opts) {
  auto need = [](std::string_view label, const std::filesystem::path& file) {
    if (!AssetAvailable(file))
      throw std::runtime_error(std::string(label) + " 缺失或为空  " +
                               ShowLoad::PathText(file));
  };
  auto& s = req.song;
  need("OGG", s.audio_path);
  if (auto chart = s.Choose())
    need("DSC", chart->path);
  else if (req.mode != Mode::kMovie || (!s.MusicOnly() && !s.AnimationOnly()))
    throw std::runtime_error("当前难度缺少可用的 DSC 资源");
  if (opts.video && s.MusicOnly() && !s.AnimationOnly())
    need("USM", s.movie_path.empty() ? s.second_movie_path : s.movie_path);
}
}  // namespace anydiva

#endif  // ANYDIVA_SRC_PLAYER_SHOW_LOAD_H_
