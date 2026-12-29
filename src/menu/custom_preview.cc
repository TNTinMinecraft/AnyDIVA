#include "menu/custom_preview.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <functional>
#include <future>
#include <iostream>
#include <memory>
#include <numbers>
#include <stdexcept>
#include <string>
#include <utility>

#include "actors/assets.h"
#include "actors/shirt.h"
#include "pipeline/custom_preview_gpu.h"
#include "pipeline/upload.h"
#include "resources/dsc.h"
#include "resources/rom.h"

namespace anydiva {
namespace {
using Clock = GeometryUpload::Clock;

// 造型与上传器一起移交，保证上传器引用的场景地址始终不变。
struct PreparedModel {
  std::unique_ptr<Actors> actor;
  std::unique_ptr<GeometryUpload> upload;
};

// 菜单单独指定 CMN 中的角色专属待机动作。空时间轴不携带上次演出的舞台和脚本。
PreparedModel PrepareModel(const Rom& rom, const std::string& look,
                           const std::atomic_bool& stop,
                           const std::shared_ptr<const ShirtDesign>& draft) {
  if (stop.load())
    return {};
  Song song{};
  song.cast[0] = look.substr(0, 3);
  song.parts[0][1] = "CMN_MODULE_" + song.cast[0] + "_CUSTOM";
  PreparedModel model;
  model.actor = std::make_unique<Actors>(rom, song, ChartTimeline{}, look);
  if (stop.load())
    return {};
  if (draft)
    model.actor->PreviewShirt(rom, *draft);
  model.actor->Sample(0);
  if (!model.actor->VisibleSlots())
    throw std::runtime_error("Missing customization pose");
  model.upload =
      std::make_unique<GeometryUpload>(model.actor->scene, true, stop);
  return model;
}
}  // namespace

struct CustomPreview::State {
  // 每次只解一套服装。快速滚动时取消当前请求，等它完成后直接加载最后的选择。
  std::string requested, running;
  std::uint64_t shirt_revision{};
  std::shared_ptr<const ShirtDesign> draft;
  std::atomic_bool stop{false};
  std::future<PreparedModel> pending;
  PreparedModel current;
  std::unique_ptr<Geometry> geometry;
  std::unique_ptr<CustomPreviewGpu> gpu;
  double start{}, last{};
  bool failed{};

  // 确保异步任务先于借用的取消标记和 ROM 销毁。
  ~State() {
    stop = true;
    if (pending.valid())
      pending.wait();
  }

  // 上传器借用了演员场景，需先释放上传器才能销毁演员。
  void ReleaseModel() {
    geometry.reset();
    current.upload.reset();
    current.actor.reset();
  }

  // 释放渲染线程持有的资源。只有完成或丢弃上一任务后才重置取消标记。
  void Select(std::string_view outfit,
              std::shared_ptr<const ShirtDesign> design = {}) {
    // 对同一槽的保存与未保存试穿都会改变像素，不能仅凭服装键复用预览。
    auto revision = ShirtRevision(ShirtSlot(outfit));
    if (requested == outfit && revision == shirt_revision && draft == design)
      return;
    stop = true;
    requested = outfit;
    shirt_revision = revision;
    draft = std::move(design);
    ReleaseModel();
    failed = false;
  }

  // 尝试接收后台产物。当前帧未完成时交还菜单，避免等待 I/O 或纹理上传。
  bool Prepare(const Rom& rom, double time) {
    if (pending.valid()) {
      if (pending.wait_for(std::chrono::seconds(0)) !=
          std::future_status::ready)
        return false;
      if (stop.load() || running != requested)
        pending = {};
      else
        current = pending.get();
    }
    if (!current.actor) {
      stop = false;
      running = requested;
      pending = std::async(std::launch::async, PrepareModel, std::cref(rom),
                           running, std::cref(stop), draft);
      return false;
    }
    if (!geometry) {
      geometry = current.upload->Advance(
          Clock::now() + std::chrono::milliseconds(2), 8u << 20);
      if (!geometry)
        return false;
      current.upload.reset();
      start = time;
      last = 0;
      if (!gpu)
        gpu = std::make_unique<CustomPreviewGpu>();
    }
    return true;
  }
};

CustomPreview::CustomPreview() = default;
CustomPreview::~CustomPreview() = default;

bool CustomPreview::Ready() const {
  return state_ && !state_->failed && state_->geometry && state_->gpu;
}

bool CustomPreview::Failed() const {
  return state_ && state_->failed;
}

void CustomPreview::Clear() {
  if (!state_)
    return;
  state_->Select({});
  state_->gpu.reset();
  CollectCancelled();
}

void CustomPreview::CollectCancelled() {
  if (!state_ || !state_->requested.empty())
    return;
  auto& pending = state_->pending;
  if (!pending.valid() ||
      pending.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
    state_.reset();
}

bool CustomPreview::Matches(std::string_view outfit) const {
  return state_ && !state_->draft && !state_->failed &&
         state_->requested == outfit &&
         state_->shirt_revision == ShirtRevision(ShirtSlot(outfit));
}

void CustomPreview::Swap(CustomPreview& other) noexcept {
  state_.swap(other.state_);
}

ImTextureID CustomPreview::Draw(const Rom& rom, std::string_view outfit,
                                bool toon, double time, int turn, int zoom,
                                std::shared_ptr<const ShirtDesign> draft,
                                int channel) {
  if (outfit.empty() || !std::isfinite(time) || !ImGui::GetCurrentContext() ||
      !ImGui::GetIO().BackendRendererName)
    return 0;
  if (!state_)
    state_ = std::make_unique<State>();
  auto& s = *state_;
  s.Select(outfit, std::move(draft));
  if (s.failed)
    return 0;
  try {
    if (!s.Prepare(rom, time))
      return 0;
    // UI 时钟可能因切换标签暂停，预览只走正常步长，避免在一帧内补算整段离开时间。
    const double elapsed = std::clamp(time - s.start, 0., s.last + .1);
    if (elapsed != s.last) {
      s.current.actor->Sample(elapsed);
      s.last = elapsed;
      s.start = time - elapsed;
    }
    // 镜头绕角色转动，不改模型和物理历史。离开试穿页由所属页面重置档位。
    const float angle = turn * (std::numbers::pi_v<float> / 12);
    return s.gpu->Render(s.current.actor->scene, *s.geometry, toon, angle,
                         1.f + zoom * .25f, channel);
  } catch (const std::exception& error) {
    std::cerr << "Costume preview " << outfit << ": " << error.what() << '\n';
    s.failed = true;
    s.ReleaseModel();
    s.gpu.reset();
    return 0;
  }
}
}  // namespace anydiva
