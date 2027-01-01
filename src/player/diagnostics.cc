#include <fstream>
#include <iomanip>
#include <locale>
#include <stdexcept>

#include "debug/rig_debug.h"
#include "gameplay/hud.h"
#include "gameplay/rhythm.h"
#include "pipeline/pipeline.h"
#include "player/show.h"
#include "player/show_load.h"
#include "scene/stages.h"

namespace anydiva::player {

namespace {
/// 照片屏障和终场冻结可能让主场景短暂落后于音乐。尚未提交任何场景时沿用音频秒数。
double PresentedTime(const ActorClock& clock, double audio_seconds) {
  return clock.Time() == ActorClock::kUnseen ? audio_seconds : clock.Time();
}

/// 从提交画面使用的写骨缓存导出可见发束世界端点（米）。不重新采样，也不依赖原版坐标。
void WriteHairFrame(const Actors& actors, fs::path path) {
  std::ofstream out(path += ".hair.csv");
  out.imbue(std::locale::classic());
  out << std::setprecision(9) << "actor,chain,node,x,y,z\n";
  rig::HairReport report;
  for (int slot = 0; slot < 6; ++slot) {
    if (!actors.InspectHair(slot, report))
      continue;
    for (const auto& link : report.links)
      out << slot << ',' << std::quoted(std::string(link.strand)) << ','
          << link.index + 1 << ',' << link.end.x << ',' << link.end.y << ','
          << link.end.z << '\n';
  }
  out.close();
  if (!out)
    throw std::runtime_error("Incomplete actor clock diagnostics");
}
}  // namespace

// 截图提交时同步记录脚本位置、演员与实际渲染参数，使用相同文件名前缀关联 CSV。
void Show::ExportFrame(const std::string& path, double t,
                       const Renderer& renderer) const {
  auto file = fs::path(reinterpret_cast<const char8_t*>(path.c_str()));
  std::ofstream out(fs::path(file) += ".debug.txt");
  if (!out)
    throw std::runtime_error("Cannot write frame diagnostics");
  // 抽帧回归按小数点解析时钟和曝光，不使用系统的区域小数分隔符。
  out.imbue(std::locale::classic());
  const auto scene_time = PresentedTime(actor_clock, t);
  out << std::fixed << std::setprecision(6) << "PV " << request.song.id << "  "
      << request.song.title << "\ntime " << t << "  frame " << t * 60
      << "\nchart " << level << "  branch " << timeline.branch << "  DSC "
      << timeline.script.name << "\nstage "
      << (stages && playback.draw_stage && params->StageVisible(scene_time)
              ? stages->name
              : "-")
      << "  cast " << request.cast << "\nbackend " << renderer.Backend()
      << "  style " << (toon ? "MM" : "FT") << "  submits "
      << renderer.SceneSubmits() << "\naudio "
      << ShowLoad::PathText(request.song.audio_path) << "  video frame "
      << uploaded << "\nwarning " << warning << '\n';
  if (scene_time != t)
    out << "scene_time " << scene_time << '\n';
  if (photo_pose_steps)
    out << "photo_poses " << photo_pose_steps << " last " << photo_pose_time
        << '\n';
  if (movie || second_movie) {
    const auto active = SelectMovie(scene_time);
    auto layer = active.slot.update_only                   ? "UPDATE"
                 : movie_layer == VideoLayer::kFull        ? "VIDEO"
                 : movie_layer == VideoLayer::kBack        ? "BACK"
                 : movie_layer == VideoLayer::kFront       ? "FRONT"
                 : movie_layer == VideoLayer::kTextureOnly ? "TEXTURE"
                                                           : "HIDDEN";
    out << "movie layer " << layer << "  display " << active.slot.display
        << "  slot " << active.index << "  surface "
        << (request.song.movie_surface.empty() ? "default"
                                               : request.song.movie_surface)
        << '\n';
  }
  if (actors)
    out << "actors " << actors->size() << "  chains " << actors->Chains()
        << "  CLS " << actors->Sheets() << "  OPD " << actors->Recorded()
        << "  props " << actors->Props() << '\n';
  if (actors)
    for (const auto& head : actors->scene.heads) {
      out << "head";
      for (auto x : head)
        out << ' ' << x;
      out << '\n';
    }
  if (game)
    out << "score " << game->score << "  combo " << game->combo << "  life "
        << game->life << "  offset " << offset << '\n';
  if (renderer.camera.valid) {
    auto& c = renderer.camera;
    out << "eye " << c.eye[0] << " " << c.eye[1] << " " << c.eye[2]
        << "\ntarget " << c.target[0] << " " << c.target[1] << " "
        << c.target[2] << "\nfov " << c.fov << "  near " << c.near_clip
        << "  exposure " << c.lighting.exposure << '\n'
        << "auto exposure " << c.lighting.auto_exposure << "  PSE "
        << c.lighting.pse_exposure_scale << "  fade " << c.lighting.fade_mode;
    for (float value : c.lighting.fade_color)
      out << ' ' << value;
    out << '\n';
  }
  if (!timeline.script.commands.empty()) {
    int at = timeline.script.LastAt(scene_time, timeline.branch);
    if (at >= 0) {
      const auto& cmd = timeline.script.commands.at(at);
      out << "DSC offset " << cmd.offset << "  " << cmd.Name();
      for (int a : timeline.script.Args(cmd))
        out << " " << a;
      out << '\n';
    }
  }
  // 与 C# 的 TimelineReport 同步保留断点、循环、书签，便于从截图复现原来的定位状态。
  const auto& nav = playback.navigation;
  out << "timeline cut " << nav.cut << "  scene " << nav.scene << "  loop "
      << nav.loop << "  A " << nav.a << "  B " << nav.b << "\nbookmarks "
      << nav.bookmarks.size();
  for (double bookmark : nav.bookmarks)
    out << ' ' << bookmark;
  out << '\n';
  out.close();
  if (!out)
    throw std::runtime_error("Incomplete frame diagnostics");
  if (actors && !opts.measured_ratios.empty())
    WriteHairFrame(*actors, file);
  playback.Save(file += ".perf.csv");
}

// 面板只返回命令和跳转目标，由 Show 在结束 ImGui 窗口之后统一处理播放定位。
void Show::Diagnostics(double t, Renderer& r) {
  auto& d = playback;
  double target = -1;
  if (d.begin(debug)) {
    ImGui::PushID(d.tab);
    auto& s = request.song;
    ImGui::Text("PV%03d    %.4f s    %s    %d 次提交", s.id, t, r.Backend(),
                r.SceneSubmits());
    switch (d.tab) {
      case 0: {
        ImGui::TextWrapped("%s    %s", s.title.c_str(), s.artist.c_str());
        ImGui::Text("BPM %d   %s   %s / %s   %s", s.bpm, level.c_str(),
                    Timestamp(t).c_str(), Timestamp(Duration()).c_str(),
                    audio->Audible() ? "音频设备" : "静音");
        auto action =
            d.Controls(audio->Paused(), toon, pipeline, lyrics, fixed);
        if (action == PlaybackDebug::Action::kPause)
          Pause(!audio->Paused());
        if (action == PlaybackDebug::Action::kStyle)
          SwitchStyle();
        ImGui::TextWrapped("DSC   %s", timeline.script.name.c_str());
        ImGui::Text("分支   %s%s", timeline.branch == 1 ? "通常" : "成功",
                    request.auto_branch ? "  ·  自动判定" : "");
        if (!game && timeline.script.has_alternates) {
          ImGui::SameLine();
          if (ImGui::Button("切换分支并重新载入"))
            branch_request = 3 - timeline.branch;
        }
        ImGui::Text("音效 %d    演出者 %d    视频帧 %d", mixed_sounds,
                    actors ? int(actors->size()) : 0, uploaded);
        ImGui::TextDisabled("F4 翻页    Shift+F4 上一页    Ctrl+F1 叠加页");
        ImGui::TextDisabled("F9 移动窗口    F10 复位    F12 叠加    Ctrl+F3 键位");
        break;
      }
      case 1:
      case 10:
        if (actors) {
          if (d.tab == 1)
            d.rig.Skeleton(*actors);
          else
            d.rig.Physics(*actors);
        } else
          ImGui::TextDisabled("此画面没有可检查的角色");
        break;
      case 2:
        d.Camera(r.camera, fixed);
        break;
      case 3:
        d.Lights(r.camera);
        break;
      case 4:
        d.Layers(r, -1, toon);
        break;
      case 5:
        d.Events(PresentedTime(actor_clock, t), !game, target, audio->Paused());
        break;
      case 6:
        d.Resources(s, effects, stages.get(), actors.get(), cameras.size(),
                    movie || second_movie);
        break;
      case 7:
        d.dsc.Draw(timeline, PresentedTime(actor_clock, t), !game, target);
        break;
      case 8:
        d.Overlays();
        break;
      case 9:
        d.Performance(opts.output, s.id, !game);
        break;
      case 11:
        if (game)
          hud->Inspect(*game, t, Lanes(down), offset);
        else {
          if (!hud)
            hud = std::make_unique<RhythmHud>(timeline);
          hud->InspectMv(t, target);
        }
        break;
      case 12:
        if (!game) {
          if (ImGui::Button("上一帧"))
            target = d.navigation.StepFrame(t, -1);
          ImGui::SameLine();
          if (ImGui::Button("下一帧"))
            target = d.navigation.StepFrame(t, 1);
          ImGui::SameLine();
          if (ImGui::Button(audio->Paused() ? "继续" : "暂停"))
            Pause(!audio->Paused());
          ImGui::TextDisabled("↑ / ↓ 切镜头    PgUp / PgDn 切场次");
          d.Position(t, Duration(), target);
          d.Events(t, true, target, audio->Paused());
        } else
          ImGui::TextWrapped(
              "请在 MV 鉴赏中使用逐帧定位和循环，演奏时由谱面时钟控制进度。");
        break;
      case 13:
        r.Graphics().QualityUi();
        d.RenderTools(pipeline);
        break;
    }
    if (!warning.empty())
      ImGui::TextWrapped("%s", warning.c_str());
    if (stages && !stages->error.empty())
      ImGui::TextWrapped("%s", stages->error.c_str());
    ImGui::PopID();
  }
  ImGui::End();
  if (!game && target >= 0) {
    Pause(true);
    Seek(target);
  }
}

}  // namespace anydiva::player
