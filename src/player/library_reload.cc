#include "player/library_reload.h"

#include <chrono>
#include <exception>
#include <stdexcept>
#include <type_traits>
#include <utility>

#include "app/preferences.h"

namespace anydiva::player {
namespace {
// 选曲页面不能引用空表。初次启动和重挂都在构造菜单前检查。
Rom Checked(Rom source) {
  if (source.songs.empty())
    throw std::runtime_error("没有可用曲目，请检查资源目录与 DLC 设置");
  return source;
}

// 沿用原挂载的模组目录、顺序配置和临时开关，仅翻译这次选定的语言代码。
AssetOptions MountOptions(const Options& session, const AssetReload& request) {
  auto options = session.assets;
  options.language =
      request.menu_language == "ja" ? "base" : request.menu_language;
  options.dlc = request.dlc;
  return options;
}
}  // namespace

LibraryState::LibraryState(Rom source, const Options& settings)
    : rom(Checked(std::move(source))),
      options(settings),
      scores(options.DataDirectory() / "rhythm-scores.json", rom),
      menu(rom, options, scores) {
}

LibraryHost::LibraryHost(Rom source, Options& session)
    : session_(session),
      current_(std::make_unique<LibraryState>(std::move(source), session)) {
}

void LibraryHost::Commit(Rom next) {
  auto remembered = hidden_;
  if (remembered && (request_->pv != remembered->replacement ||
                     request_->level != remembered->replacement_level))
    remembered.reset();
  if (request_->dlc && remembered && next.Find(remembered->pv)) {
    request_->pv = remembered->pv;
    request_->level = remembered->level;
  }
  if (request_->dlc)
    remembered.reset();
  Options settings = session_;
  settings.assets = MountOptions(session_, *request_);
  settings.menu_language = request_->menu_language;
  settings.rom = next.source;
  // 启动参数已被第一次演出消费，不能在新挂载中重放或把旧阵容套给回退曲目。
  settings.pv = next.Find(request_->pv) ? request_->pv : 0;
  settings.mode = Mode::kLibrary;
  settings.menu = request_->page == "imgui" ? "imgui" : "rom";
  settings.start = 0;
  settings.cast.clear();
  settings.difficulty.clear();
  settings.alternate_pv = false;
  if (session_.prefs) {
    current_->menu.StorePreferences();
    settings.prefs = std::make_shared<Preferences>(*session_.prefs);
    settings.toon = settings.prefs->style == "mm";
    settings.branch = settings.prefs->branch;
    settings.auto_branch = settings.prefs->auto_branch;
    settings.offset = settings.prefs->offset;
  }
  auto candidate = std::make_unique<LibraryState>(std::move(next), settings);
  candidate->menu.RestoreAssetReload(*request_);
  candidate->menu.StorePreferences();
  if (!request_->dlc && request_->dlc_changed && request_->pv && !settings.pv &&
      settings.prefs && settings.prefs->pv &&
      candidate->rom.Find(settings.prefs->pv)) {
    remembered = HiddenSelection{request_->pv, request_->level,
                                 settings.prefs->pv, settings.prefs->level};
  }
  if (settings.prefs)
    settings.pv = settings.prefs->pv;
  // 以上各步都可能抛出异常。直到这里才更换演出参数和整套菜单，旧资源在当前帧释放。
  static_assert(std::is_nothrow_move_assignable_v<Options>);
  session_ = std::move(settings);
  current_.swap(candidate);
  hidden_ = remembered;
}

LibraryHost::Result LibraryHost::Update() {
  try {
    if (!Pending()) {
      request_ = current_->menu.TakeAssetReload();
      if (!request_)
        return Result::kIdle;
      if (!current_->menu.AssetReloadCancelled()) {
        pending_ = std::async(std::launch::async,
                              [source = current_->rom.source,
                               assets = MountOptions(session_, *request_)] {
                                return Rom::Open(source, assets);
                              });
        return Result::kPending;
      }
    }
    // 取消后后台任务只负责善后。不要在主线程销毁尚未完成的 async future。
    if (Pending() &&
        pending_.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
      return Result::kPending;
    if (current_->menu.AssetReloadCancelled()) {
      pending_ = {};
      request_.reset();
      current_->menu.RejectAssetReload();
      return Result::kCancelled;
    }
    Commit(pending_.get());
    request_.reset();
    return Result::kCommitted;
  } catch (const std::exception& error) {
    // Commit() consumes the ready future before constructing the replacement
    // menu.  Clear the handle as well when construction fails, otherwise a
    // second Update() sees a valid future but no request_ and tries to commit
    // through a null request after the error has already been reported.
    pending_ = {};
    request_.reset();
    current_->menu.RejectAssetReload(std::string("资源载入失败  ") +
                                     error.what());
    return Result::kFailed;
  }
}
}  // namespace anydiva::player
