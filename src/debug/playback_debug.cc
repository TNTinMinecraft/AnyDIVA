#include "debug/playback_debug.h"

#include <algorithm>
#include <array>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <locale>
#include <sstream>
#include <stdexcept>
#include <string>

#include <imgui.h>

#include "actors/assets.h"
#include "effects/effects.h"
#include "pipeline/pipeline.h"
#include "platform/runtime.h"
#include "resources/rom.h"
#include "scene/stages.h"

namespace anydiva {
namespace {
constexpr const char* kTabNames[] = {"播放", "骨骼", "镜头", "光照", "图层",
                                     "事件", "资源", "DSC",  "叠加", "性能",
                                     "物理", "判定", "定位", "渲染"};
constexpr int kTabCount = IM_ARRAYSIZE(kTabNames);
constexpr const char* kEventNames[] = {"全部", "场次", "镜头", "动作",
                                       "歌词", "视频", "取景", "景深"};

// ImGui 使用 UTF-8，保留 Windows 原生宽字符路径中的非 ASCII 部分。
std::string Utf8Path(const std::filesystem::path& p) {
  auto u = p.u8string();
  return {reinterpret_cast<const char*>(u.data()), u.size()};
}

// 直接从已保存样本取值供 ImGui 画线，避免每帧为三条曲线构造临时数组。
template <auto Member>
float PointValue(void* data, int index) {
  const auto& frames = static_cast<const PlaybackDebug*>(data)->frames;
  return float(frames[std::size_t(index)].*Member);
}

// 当目标不存在时禁用按钮，显示上一帧或下一个事件所对应的秒数。
void JumpButton(const char* label, double time, double& target) {
  ImGui::BeginDisabled(time < 0);
  if (ImGui::Button(label) && time >= 0)
    target = time;
  if (time >= 0)
    ImGui::SetItemTooltip("%.5f s   #%.2f", time, time * DebugTimeline::kFps);
  ImGui::EndDisabled();
}

// 让固定宽度的控件在窄窗口中换行，避免删除书签或区间按钮出界。
void NextButton(const char* label, bool checkbox = false) {
  const auto& style = ImGui::GetStyle();
  const float extra = checkbox
                          ? ImGui::GetFrameHeight() + style.ItemInnerSpacing.x
                          : 2 * style.FramePadding.x;
  const float width =
      ImGui::CalcTextSize(label).x + extra + style.ItemSpacing.x;
  if (ImGui::GetItemRectMax().x + width <
      ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x)
    ImGui::SameLine();
}

// 设置或跳转单个循环端点，始终使用音频时钟的原始双精度秒数。
void EndpointButton(const char* set_label, const char* seek_label, double time,
                    double& endpoint, double& target) {
  if (ImGui::Button(set_label))
    endpoint = time;
  NextButton(seek_label);
  JumpButton(seek_label, endpoint, target);
}
}  // namespace

bool PlaybackDebug::begin(bool& open) {
  const auto& view = *ImGui::GetMainViewport();
  const auto size = view.WorkSize;
  const float em = ImGui::GetFontSize();
  const float margin = .65f * em;
  const float top = std::min(3.f * em, size.y * .12f);
  const ImVec2 limit{std::max(1.f, size.x - 2 * margin),
                     std::max(1.f, size.y - top - margin)};
  const float width = std::clamp(size.x * .5f, 30.f * em, 40.f * em);
  const float height = std::max(16.f * em, size.y - top - 7.f * em);
  ImGui::SetNextWindowSizeConstraints(
      {std::min(17.f * em, limit.x), std::min(8.f * em, limit.y)}, limit);
  ImGui::SetNextWindowSize({std::min(width, limit.x),
                            std::min({height, 36.f * em, limit.y})},
                           ImGuiCond_FirstUseEver);
  // F9 只定位一次，此后仍可拖动。窗口缩小时把标题栏带回可操作区域。
  const bool shrink = size.x < last_display_.x || size.y < last_display_.y;
  const float pivot = dock == 1 ? 0.f : dock == 2 ? 1.f : .5f;
  ImGui::SetNextWindowPos(
      {view.WorkPos.x + margin + pivot * limit.x, view.WorkPos.y + top},
      dock != positioned_dock_ || shrink ? ImGuiCond_Always
                                         : ImGuiCond_FirstUseEver,
      {pivot, 0.f});
  positioned_dock_ = dock;
  last_display_ = size;
  if (!ImGui::Begin("播放调试###PlaybackDebug", &open))
    return false;
  const float middle = ImGui::GetWindowPos().x + ImGui::GetWindowWidth() * .5f;
  right_overlay_frame_ = middle <= view.WorkPos.x + size.x * .5f
                             ? ImGui::GetFrameCount()
                             : -1;
  const float cell = 3.f * em + ImGui::GetStyle().CellPadding.x * 2;
  const int columns =
      std::clamp(int(ImGui::GetContentRegionAvail().x / cell), 1, 7);
  if (ImGui::BeginTable("##debugTabs", columns,
                        ImGuiTableFlags_SizingStretchSame)) {
    for (int i = 0; i < kTabCount; ++i) {
      ImGui::TableNextColumn();
      std::string id = std::string(kTabNames[i]) + "##tab" + std::to_string(i);
      if (ImGui::Selectable(id.c_str(), tab == i, 0,
                            {0, ImGui::GetFrameHeight()}))
        tab = i;
    }
    ImGui::EndTable();
  }
  ImGui::Separator();
  return true;
}

PlaybackDebug::Action PlaybackDebug::Controls(bool paused, bool toon,
                                              bool& pipeline, bool& lyrics,
                                              bool& fixed) {
  Action result = Action::kNone;
  if (ImGui::Button(paused ? "继续" : "暂停"))
    result = Action::kPause;
  NextButton("卡通着色 F2", true);
  if (ImGui::Checkbox("卡通着色 F2", &toon))
    result = Action::kStyle;
  NextButton("图形管线 Ctrl+F4", true);
  ImGui::Checkbox("图形管线 Ctrl+F4", &pipeline);
  ImGui::Checkbox("歌词", &lyrics);
  ImGui::SameLine();
  ImGui::Checkbox("固定镜头", &fixed);
  return result;
}

void PlaybackDebug::Resources(const Song& song, const ShowEffects& effects,
                              const Stages* stages, const Actors* actors,
                              std::size_t cameras, bool movie) {
  if (stages)
    ImGui::TextWrapped("舞台  %s    驻留 %zu    估算 %.1f / %.1f MiB",
                       stages->name.c_str(), stages->Cached(),
                       double(stages->Bytes()) / 1048576,
                       double(stages->Budget()) / 1048576);
  else
    ImGui::TextDisabled("当前没有 3D 舞台");
  ImGui::TextWrapped("相机 %zu   粒子库 %d   音效库 %d   文件 %d   %.1f MiB",
                     cameras, effects.particle_banks, effects.sound_banks,
                     effects.members, double(effects.bytes) / 1048576);
  ImGui::TextWrapped("播放 %d    停止 %d    未匹配 %d    缺少资源 %d",
                     effects.play, effects.stop,
                     effects.unresolved_play + effects.unresolved_stop,
                     effects.missing);
  if (actors)
    ImGui::TextWrapped("物理链 %zu    布料 %zu    OPD %zu    道具 %zu",
                       actors->Chains(), actors->Sheets(), actors->Recorded(),
                       actors->Props());
  ImGui::TextWrapped("OGG   %s", Utf8Path(song.audio_path).c_str());
  if (auto chart = song.Choose())
    ImGui::TextWrapped("DSC   %s", Utf8Path(chart->path).c_str());
  if (movie)
    ImGui::TextWrapped("USM   %s", Utf8Path(song.movie_path).c_str());
  if (!effects.notes.empty())
    ImGui::TextWrapped("%s", effects.notes.c_str());
}

void PlaybackDebug::RenderTools(bool& pipeline) {
  ImGui::Checkbox("像素放大镜 Ctrl+F12", &magnifier);
  ImGui::Checkbox("图形管线与缓冲区 Ctrl+F4", &pipeline);
  ImGui::TextWrapped("Shift+F6 切换 MSAA     F8 导出画面、通道和性能记录");
}

void PlaybackDebug::Performance(const std::filesystem::path& directory, int pv,
                                bool mv) {
  if (mv) {
    ImGui::Checkbox("MV 性能看板", &show_dashboard);
    ImGui::SetItemTooltip("隐藏调试窗口或按 F7 后仍显示。\n"
                          "FPS 取最近 60 帧。\n"
                          "1%% Low 按最近 600 帧中最慢 1%% 的平均帧时换算。\n"
                          "不足 100 帧时显示 --。");
  }
  ImGui::Checkbox("记录性能", &record);
  ImGui::SameLine();
  if (ImGui::Button("导出 CSV"))
    ExportStats(directory, pv);
  ImGui::Text("已记录 %zu / %zu 帧", frames.size(), frame_limit);
  if (!notice.empty())
    ImGui::TextWrapped("%s", notice.c_str());
  if (frames.empty())
    return;
  // 直接采样队列，无须在帧循环中复制全部历史记录。
  auto plot = [&](const char* label, auto getter, float limit) {
    ImGui::PlotLines(label, getter, this, int(frames.size()), 0, nullptr, 0,
                     limit, {0, 54});
  };
  plot("帧间隔 ms", PointValue<&Frame::ms>, 100);
  plot("GPU ms", PointValue<&Frame::gpu_ms>, 100);
  const auto& f = frames.back();
  if (f.memory > 0)
    plot("常驻内存 MiB", PointValue<&Frame::memory>, FLT_MAX);
  ImGui::TextWrapped(
      "当前 %.2f ms / GPU %.2f ms   Draw %u   Tri %u   GPU %.1f MiB", f.ms,
      f.gpu_ms, f.draws, f.triangles, f.gpu_memory);
  if (f.memory > 0)
    ImGui::TextWrapped("常驻内存 %.1f MiB    纹理 %d    缓冲区 %d", f.memory,
                       f.textures, f.buffers);
  else
    ImGui::TextWrapped("常驻内存不可用    纹理 %d    缓冲区 %d", f.textures,
                       f.buffers);
  const auto& c = f.costs;
  ImGui::TextWrapped(
      "主线程 ms   舞台 %.2f    上传 %.2f    角色 %.2f    3D 提交 %.2f",
      c.stage, c.upload, c.actor, c.scene);
  ImGui::TextWrapped(
      "视频 %.2f    AET %.2f    前景 %.2f    图块 %u    CPU 图层 %u", c.video,
      c.aet, c.composite, c.aet_draws, c.cpu_layers);
  // 面板本身还在本帧绘制中，使用最后一次已经完成的提交。
  const auto& last =
      !f.complete && frames.size() > 1 ? frames[frames.size() - 2] : f;
  if (last.complete)
    ImGui::TextWrapped("上一帧提交 ms   ImGui %.2f    bgfx 帧交换 %.2f",
                       last.submission.gui, last.submission.bgfx);
}

void PlaybackDebug::Finish(double time, float interval,
                           Renderer::Submission submission) {
  if (!record || frames.empty())
    return;
  auto& f = frames.back();
  if (f.complete || f.time != time)
    return;
  if (interval > 0)
    f.ms = interval;
  f.submission = submission;
  f.complete = true;
}

void PlaybackDebug::Collect(double t, Renderer& renderer) {
  const auto* s = bgfx::getStats();
  if (!s)
    return;
  Frame f{};
  f.time = t;
  f.costs = costs;
  f.ms = float(std::max(0.f, ImGui::GetIO().DeltaTime) * 1000.f);
  const auto gpu_ticks =
      s->gpuTimeEnd > s->gpuTimeBegin ? s->gpuTimeEnd - s->gpuTimeBegin : 0;
  f.gpu_ms = s->gpuTimerFreq > 0
                 ? float(double(gpu_ticks) * 1000.0 / double(s->gpuTimerFreq))
                 : 0.f;
  f.scene_draws = renderer.SceneSubmits();
  f.draws = s->numDraw;
  f.triangles = s->numPrims[bgfx::Topology::TriList];
  f.textures = s->numTextures;
  f.buffers = s->numVertexBuffers + s->numIndexBuffers +
              s->numDynamicVertexBuffers + s->numDynamicIndexBuffers;
  f.gpu_memory = double(std::max<int64_t>(0, s->gpuMemoryUsed)) / 1048576.0;
  ++memory_tick;
  if (memory_tick == 1 || (memory_tick & 31u) == 0)
    working_set = double(platform::ResidentBytes().value_or(0)) / 1048576.0;
  f.memory = working_set;
  if (record) {
    frames.push_back(f);
    while (frames.size() > frame_limit)
      frames.pop_front();
  }
}

void DebugGuides::Draw(ImVec2 origin, ImVec2 size) const {
  if (!Lines() || !(size.x > 0 && size.y > 0))
    return;
  auto* list = ImGui::GetBackgroundDrawList();
  auto point = [&](float u, float v) {
    return ImVec2{origin.x + size.x * u, origin.y + size.y * v};
  };
  list->PushClipRect(origin, point(1, 1), true);
  if (thirds) {
    for (float k : {1.f / 3, 2.f / 3}) {
      list->AddLine(point(k, 0), point(k, 1), 0x88ffffff);
      list->AddLine(point(0, k), point(1, k), 0x88ffffff);
    }
  }
  if (safe) {
    list->AddRect(point(.05f, .05f), point(.95f, .95f), 0xbbffff55);
    list->AddRect(point(.10f, .10f), point(.90f, .90f), 0xcc48cfff);
  }
  if (center) {
    const auto c = point(.5f, .5f);
    list->AddLine({c.x - 14, c.y}, {c.x + 14, c.y}, 0xffffffff);
    list->AddLine({c.x, c.y - 14}, {c.x, c.y + 14}, 0xffffffff);
    list->AddCircle(c, 5, 0xff308aff);
  }
  list->PopClipRect();
}

void DebugGuides::Position(ImVec2 origin, ImVec2 size) const {
  if (!mouse)
    return;
  const auto p = ImGui::GetMousePos();
  if (!ImGui::IsMousePosValid(&p) || !(size.x > 0 && size.y > 0)) {
    ImGui::TextDisabled("等待鼠标进入画面");
    return;
  }
  const float u = (p.x - origin.x) / size.x, v = (p.y - origin.y) / size.y;
  if (u < 0 || u >= 1 || v < 0 || v >= 1) {
    ImGui::TextDisabled("鼠标在演出画面外");
    return;
  }
  ImGui::Text("像素 %.0f, %.0f    ROM %.1f, %.1f", p.x, p.y, u * 1920,
              v * 1080);
  ImGui::Text("谱面 %.2f, %.2f    画面 %.0f × %.0f", u * 480, v * 272, size.x,
              size.y);
}

void PlaybackDebug::Dashboard() const {
  if (!show_dashboard)
    return;
  const auto& view = *ImGui::GetMainViewport();
  const float em = ImGui::GetFontSize();
  const float pad = .6f * em;
  ImGui::SetNextWindowPos({view.WorkPos.x + pad, view.WorkPos.y + pad});
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {pad, .35f * em});
  ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, .4f * em);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.f);
  ImGui::PushStyleColor(ImGuiCol_WindowBg, IM_COL32(10, 17, 24, 210));
  constexpr auto flags = ImGuiWindowFlags_NoDecoration |
                         ImGuiWindowFlags_AlwaysAutoResize |
                         ImGuiWindowFlags_NoSavedSettings |
                         ImGuiWindowFlags_NoFocusOnAppearing |
                         ImGuiWindowFlags_NoInputs;
  if (ImGui::Begin("###MvFrameRate", nullptr, flags)) {
    auto metric = [em](const char* label, float value, ImVec4 color) {
      ImGui::TextColored(color, "%s", label);
      ImGui::SameLine(0, .35f * em);
      // 按最宽的常用读数预留空间，避免数值跨过 10 或 100 时窗口来回跳动。
      const float left = ImGui::GetCursorPosX();
      char text[24] = "--";
      if (value > 0)
        std::snprintf(text, sizeof(text), "%.1f", value);
      const float space =
          ImGui::CalcTextSize("000.0").x - ImGui::CalcTextSize(text).x;
      ImGui::SetCursorPosX(left + std::max(0.f, space));
      ImGui::TextColored({1, 1, 1, 1}, "%s", text);
    };
    metric("FPS", frame_rate.Fps(), {.39f, .94f, .84f, 1});
    if (view.WorkSize.x >= 15.f * em)
      ImGui::SameLine(0, em);
    metric("1% Low", frame_rate.Low(), {1.f, .8f, .49f, 1});
  }
  ImGui::End();
  ImGui::PopStyleColor();
  ImGui::PopStyleVar(3);
}

void PlaybackDebug::ToggleTool(bool zoom, bool panels) {
  bool& enabled = zoom ? magnifier : overlay;
  bool& standalone = zoom ? magnifier_only_ : overlay_only_;
  // F7 已遮挡工具时，第一次按键应显式打开它，不应关掉当前无法看到的旧状态。
  enabled = !(enabled && (panels || standalone));
  standalone = !panels && enabled;
  if (!zoom && enabled && !show_clock && !show_fps && !show_events &&
      !rig.Enabled() && !guides.Lines() && !guides.mouse)
    show_clock = show_fps = true;
}

void PlaybackDebug::Screen(double t, const Actors* actors, Renderer& renderer,
                           bool panels) {
  const bool draw_overlay = overlay && (panels || overlay_only_);
  const bool zoom = magnifier && (panels || magnifier_only_);
  // 和角色骨架、歌词及 3D 舞台使用相同的 16:9 画面。仅作屏幕投影，不读取 GPU 像素。
  const auto size = ImGui::GetIO().DisplaySize;
  const float w = std::min(size.x, size.y * 16.f / 9.f), h = w * 9.f / 16.f;
  const float x = (size.x - w) * .5f, y = (size.y - h) * .5f;
  if (draw_overlay)
    guides.Draw({x, y}, {w, h});
  const bool fps = show_fps && !show_dashboard;
  if (draw_overlay && (show_clock || fps || show_events || guides.mouse ||
                       !notice.empty())) {
    // 文字窗放在调试页另一侧并让出鼠标事件，避免挡住页签或妨碍拖动。
    const bool right = right_overlay_frame_ == ImGui::GetFrameCount();
    const float em = ImGui::GetFontSize();
    const float board_height = (size.x < 15.f * em ? 4.f : 3.f) * em;
    const float top = !right && show_dashboard ? board_height : 12.f;
    ImGui::SetNextWindowPos(
        {right ? size.x - 12 : 12, right && zoom ? 328.f : top},
        ImGuiCond_Always, {right ? 1.f : 0.f, 0});
    ImGui::Begin(
        "调试叠加###DebugOverlay", &overlay,
        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
            ImGuiWindowFlags_NoSavedSettings |
            ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoInputs);
    if (show_clock)
      ImGui::Text("时间 %.3f s", t);
    if (fps) {
      if (show_clock)
        ImGui::SameLine();
      ImGui::Text("%.1f FPS", ImGui::GetIO().Framerate);
    }
    if (!notice.empty())
      ImGui::TextWrapped("%s", notice.c_str());
    guides.Position({x, y}, {w, h});
    if (show_events && !navigation.events.empty()) {
      auto next = navigation.Neighbor(t, true);
      ImGui::Text("事件 %s", next >= 0 ? std::to_string(next).c_str() : "-");
    }
    ImGui::End();
  }
  if (actors && renderer.camera.valid &&
      (draw_overlay || (panels && rig.Enabled()))) {
    rig.Overlay(*actors, renderer.camera.vp.data(), x, y, w, h,
                bgfx::getCaps()->homogeneousDepth);
  }
  if (zoom) {
    bool keep = true;
    renderer.Graphics().Magnify(keep);
    magnifier = keep;
  }
}

void PlaybackDebug::ExportStats(const std::filesystem::path& directory,
                                int pv) {
  std::ostringstream name;
  name << "debug-pv" << std::setfill('0') << std::setw(3) << pv << ".csv";
  const auto file = directory / name.str();
  try {
    if (!directory.empty())
      std::filesystem::create_directories(directory);
    Save(file);
    notice =
        "已导出 " + std::to_string(frames.size()) + " 帧  " + Utf8Path(file);
  } catch (const std::exception& e) {
    notice = "导出失败  " + Utf8Path(file) + "  " + e.what();
  }
}

void PlaybackDebug::Save(const std::filesystem::path& file) const {
  std::ofstream out(file);
  if (!out)
    throw std::runtime_error("Cannot open performance CSV: " + Utf8Path(file));
  // 系统区域设置可能用逗号分隔小数，CSV 固定使用小数点与逗号字段分隔符。
  out.imbue(std::locale::classic());
  out << "time,frame_ms,gpu_ms,scene_draws,draws,triangles,textures,buffers,working_set_mib,gpu_memory_mib,"
         "stage_ms,stage_upload_ms,actor_ms,scene_ms,video_ms,aet_ms,foreground_ms,aet_draws,aet_cpu_layers,"
         "imgui_submit_ms,bgfx_frame_ms\n";
  out << std::fixed << std::setprecision(6);
  for (const auto& f : frames)
    out << f.time << ',' << f.ms << ',' << f.gpu_ms << ',' << f.scene_draws
        << ',' << f.draws << ',' << f.triangles << ',' << f.textures << ','
        << f.buffers << ',' << f.memory << ',' << f.gpu_memory << ','
        << f.costs.stage << ',' << f.costs.upload << ',' << f.costs.actor << ','
        << f.costs.scene << ',' << f.costs.video << ',' << f.costs.aet << ','
        << f.costs.composite << ',' << f.costs.aet_draws << ','
        << f.costs.cpu_layers << ',' << f.submission.gui << ','
        << f.submission.bgfx << '\n';
  out.close();
  if (!out)
    throw std::runtime_error("Incomplete performance CSV: " + Utf8Path(file));
}

void PlaybackDebug::Camera(const Renderer::CameraState& c, bool& fixed) {
  ImGui::Checkbox("固定全景镜头", &fixed);
  if (!c.valid) {
    ImGui::TextDisabled("当前帧没有相机数据");
    return;
  }
  ImGui::Text("眼睛  %.3f  %.3f  %.3f", c.eye[0], c.eye[1], c.eye[2]);
  ImGui::Text("目标  %.3f  %.3f  %.3f", c.target[0], c.target[1], c.target[2]);
  ImGui::Text("FOV %.3f°   近裁面 %.5f", c.fov * 57.2957795f, c.near_clip);
  ImGui::SeparatorText("相机矩阵");
  for (int row = 0; row < 4; ++row)
    ImGui::Text("%.4f  %.4f  %.4f  %.4f", c.vp[row], c.vp[4 + row],
                c.vp[8 + row], c.vp[12 + row]);
}

void PlaybackDebug::Lights(const Renderer::CameraState& c) {
  if (!c.valid) {
    ImGui::TextDisabled("当前帧没有灯光数据");
    return;
  }
  const auto& p = c.lighting;
  auto show = [&](const char* name, const ActorLight& l) {
    ImGui::TextUnformatted(name);
    ImGui::Text("方向 %.3f %.3f %.3f", l.direction[0], l.direction[1],
                l.direction[2]);
    ImGui::Text("漫反射 %.3f %.3f %.3f", l.diffuse[0], l.diffuse[1],
                l.diffuse[2]);
    ImGui::Text("环境光 %.3f %.3f %.3f", l.ambient[0], l.ambient[1],
                l.ambient[2]);
  };
  show("角色灯光", p.character);
  ImGui::Separator();
  show("舞台灯光", p.stage);
  ImGui::Text("曝光 %.3f   伽马 %.3f   饱和度 %.3f", p.exposure, p.gamma,
              p.saturation);
  ImGui::Text("阴影方向 %.3f %.3f %.3f", p.shadow_direction[0],
              p.shadow_direction[1], p.shadow_direction[2]);
}

void PlaybackDebug::Layers(Renderer& renderer, int toggle, bool toon) {
  Layers(renderer.Graphics().Settings(), toggle, toon);
}

void PlaybackDebug::Layers(PipelineSettings& o, int toggle, bool toon) {
  // 键盘和 ImGui 共用绑定表。前十项的序号对应数字键 1…0。
  struct Layer {
    const char* name;
    bool* state;
  };

  bool reflection = o.reflect != 2, dof = o.dof != 2;
  const Layer layers[] = {
      {"1  舞台", &draw_stage},
      {"2  角色", &o.characters},
      {"3  道具", &o.props},
      {"4  AET 图层", &draw_aet},
      {"5  视频", &draw_video},
      {"6  天气", &o.weather},
      {"7  阴影", &o.shadow},
      {"8  反射", &reflection},
      {toon ? "9  MM 皮肤散射" : "9  FT 皮肤散射", &o.Skin(toon)},
      {"0  泛光", &o.bloom},
      {"镜头光晕", &o.lens},
      {"景深", &dof},
      {"轮廓", &o.contour},
      {"粒子", &o.particles},
      {"水面", &o.water},
      {"雾", &o.fog},
      {"IBL", &o.ibl},
      {"舞台取景", &draw_monitor},
      {"视频贴图", &o.movie_textures},
      {"自动测光", &o.automatic},
      {"材质细节", &o.detail}};
  if (toggle >= 0) {
    if (toggle >= IM_ARRAYSIZE(layers))
      return;
    auto& state = *layers[toggle].state;
    state = !state;
  } else if (ImGui::BeginTable("##layers", 3,
                               ImGuiTableFlags_SizingStretchSame)) {
    for (const auto& layer : layers) {
      ImGui::TableNextColumn();
      ImGui::Checkbox(layer.name, layer.state);
    }
    ImGui::EndTable();
  }
  // 三态设置的 0/1 分别为跟随舞台与强制启用，暂时关闭后应恢复原有选择。
  auto apply = [](bool enabled, int& mode, int& remembered) {
    if (mode != 2)
      remembered = mode;
    mode = enabled ? remembered : 2;
  };
  apply(reflection, o.reflect, reflection_mode_);
  apply(dof, o.dof, dof_mode_);
}

void PlaybackDebug::Overlays() {
  ImGui::Checkbox("调试叠加层", &overlay);
  NextButton("F12 显隐    Ctrl+F1 打开此页");
  ImGui::TextDisabled("F12 显隐    Ctrl+F1 打开此页");
  bool rig_on = rig.Enabled();
  if (ImGui::Checkbox("骨骼和物理叠加", &rig_on))
    rig.SetPreset(rig_on);
  ImGui::Checkbox("显示 FPS", &show_fps);
  ImGui::Checkbox("显示时钟", &show_clock);
  ImGui::Checkbox("显示下一事件", &show_events);
  ImGui::Checkbox("记录性能", &record);
  ImGui::Checkbox("像素放大镜 Ctrl+F12", &magnifier);
  ImGui::SeparatorText("构图与坐标");
  // 单独选中任一工具便显示叠加层。取消选中不改动其余工具或显示偏好。
  auto toggle = [&](const char* label, bool& flag) {
    if (ImGui::Checkbox(label, &flag) && flag)
      overlay = true;
  };
  toggle("三分线", guides.thirds);
  NextButton("安全框", true);
  toggle("安全框", guides.safe);
  ImGui::SetItemTooltip("青色内缩 5%%，黄色内缩 10%%");
  NextButton("中心点", true);
  toggle("中心点", guides.center);
  NextButton("鼠标坐标", true);
  toggle("鼠标坐标", guides.mouse);
}

void PlaybackDebug::LoopControls(double t, bool paused, double& target) {
  ImGui::SeparatorText("A/B 循环");
  double a = navigation.a, b = navigation.b;
  EndpointButton("设置 A", "跳到 A", t, a, target);
  NextButton("设置 B");
  EndpointButton("设置 B", "跳到 B", t, b, target);
  NextButton("清除区间");
  if (ImGui::Button("清除区间")) {
    a = 0;
    b = navigation.duration;
    navigation.loop = false;
  }
  const float item_width =
      std::max(48.f, (ImGui::GetContentRegionAvail().x - 86.f) * .5f);
  // 两个输入独立，先设 A 再设更小的 B 时保留用户的选择并禁用循环。
  const double zero = 0, limit = navigation.duration;
  ImGui::SetNextItemWidth(item_width);
  ImGui::DragScalar("##loopA", ImGuiDataType_Double, &a, .01f, &zero, &limit,
                    "A %.5f s", ImGuiSliderFlags_AlwaysClamp);
  ImGui::SameLine();
  ImGui::SetNextItemWidth(item_width);
  ImGui::DragScalar("##loopB", ImGuiDataType_Double, &b, .01f, &zero, &limit,
                    "B %.5f s", ImGuiSliderFlags_AlwaysClamp);
  navigation.Range(a, b);
  ImGui::SameLine();
  ImGui::BeginDisabled(!navigation.Valid());
  if (ImGui::Checkbox("循环", &navigation.loop) && navigation.loop && paused &&
      (t < a || t >= b))
    target = a;
  ImGui::EndDisabled();
  if (navigation.Valid())
    ImGui::TextDisabled("时长 %.5f s    到达 B 时回到 A，B 不包含在区间内",
                        b - a);
  else
    ImGui::TextDisabled("B 须晚于 A 至少一帧");
}

void PlaybackDebug::BookmarkControls(double t, double& target) {
  if (ImGui::Button("添加书签"))
    navigation.Mark(t);
  auto& marks = navigation.bookmarks;
  ImGui::SameLine();
  ImGui::BeginDisabled(marks.empty());
  if (ImGui::Button("清空书签"))
    marks.clear();
  ImGui::EndDisabled();
  ImGui::SameLine();
  ImGui::TextDisabled("%zu 个    仅本次播放有效", marks.size());
  if (marks.empty())
    return;
  const float height =
      std::min(4.f, float(marks.size())) * ImGui::GetFrameHeightWithSpacing();
  if (ImGui::BeginChild("##marks", {0, height})) {
    ImGuiListClipper clipper;
    clipper.Begin(int(marks.size()));
    int remove = -1;
    while (clipper.Step()) {
      for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
        const double time = marks[std::size_t(i)];
        ImGui::PushID(i);
        if (ImGui::SmallButton("删除"))
          remove = i;
        ImGui::SameLine();
        char label[80];
        std::snprintf(label, sizeof label, "%.5f s   #%.2f", time,
                      time * DebugTimeline::kFps);
        if (ImGui::SmallButton(label))
          target = time;
        ImGui::PopID();
      }
    }
    if (remove >= 0)
      marks.erase(marks.begin() + remove);
  }
  ImGui::EndChild();
}

void PlaybackDebug::Events(double t, bool allow_seek, double& target,
                           bool paused) {
  // 演奏中只提交浏览与筛选控件，键盘和手柄导航也不能误触断点或改写谱面时钟。
  if (allow_seek) {
    if (ImGui::Checkbox("切镜自动暂停", &navigation.cut))
      navigation.Reset(t);
    ImGui::SameLine();
    if (ImGui::Checkbox("切场自动暂停", &navigation.scene))
      navigation.Reset(t);
  }
  ImGui::SetNextItemWidth(130);
  ImGui::Combo("##eventFilter", &navigation.filter, kEventNames,
               IM_ARRAYSIZE(kEventNames));
  if (allow_seek) {
    NextButton("上一事件");
    JumpButton("上一事件", navigation.Neighbor(t, false), target);
    NextButton("下一事件");
    JumpButton("下一事件", navigation.Neighbor(t, true), target);
    LoopControls(t, paused, target);
    BookmarkControls(t, target);
  } else
    ImGui::TextDisabled("演奏中仅可查看事件");
  ImGui::SeparatorText("事件列表");
  const auto& events = navigation.events;
  if (events.empty()) {
    ImGui::TextDisabled("当前演出没有可用事件");
    return;
  }
  // 显示完整曲目，向前后拖动滚动条可检查远处事件。筛选变化时才重建行号表。
  if (indexed_filter_ != navigation.filter || event_count_ != events.size()) {
    indexed_filter_ = navigation.filter;
    event_count_ = events.size();
    event_rows_.clear();
    for (std::size_t i = 0; i < events.size(); ++i)
      if (navigation.Matches(events[i]))
        event_rows_.push_back(i);
    last_event_ = -2;
  }
  if (event_rows_.empty()) {
    ImGui::TextDisabled("没有匹配的事件");
    return;
  }
  const auto index = std::size_t(navigation.After(t) - events.begin());
  const auto next =
      std::lower_bound(event_rows_.begin(), event_rows_.end(), index);
  const int current = int(next - event_rows_.begin()) - 1;
  ImGui::Checkbox("跟随当前事件", &event_follow_);
  ImGui::SameLine();
  ImGui::TextDisabled("%d / %zu", current + 1, event_rows_.size());
  const float height =
      std::clamp(ImGui::GetContentRegionAvail().y, 120.f, 500.f);
  if (ImGui::BeginChild("##events", {0, height})) {
    const bool scroll = event_follow_ && current != last_event_;
    const int anchor = std::max(0, current);
    ImGuiListClipper clipper;
    clipper.Begin(int(event_rows_.size()));
    if (scroll)
      clipper.IncludeItemByIndex(anchor);
    while (clipper.Step()) {
      for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
        const auto& event = events[event_rows_[row]];
        const bool active =
            current >= 0 && event.time == events[event_rows_[current]].time;
        std::string label = std::to_string(event.time) + "  ";
        if (event.kind == DebugTimeline::kCamera && event.id < 0)
          label += "编辑镜头";
        else
          label += std::string(kEventNames[event.kind]) + " " +
                   std::to_string(event.id);
        if (event.slot >= 0)
          label += "  P" + std::to_string(event.slot + 1);
        ImGui::PushID(row);
        if (ImGui::Selectable(label.c_str(), active) && allow_seek)
          target = std::max(0., event.time);
        if (scroll && row == anchor)
          ImGui::SetScrollHereY(.3f);
        ImGui::PopID();
      }
    }
    last_event_ = event_follow_ ? current : -2;
  }
  ImGui::EndChild();
}

void PlaybackDebug::Position(double t, double duration, double& target) {
  const double end = std::max(0., duration), start = 0;
  double value = std::clamp(t, start, end);
  ImGui::SetNextItemWidth(-1);
  if (ImGui::SliderScalar("##time", ImGuiDataType_Double, &value, &start, &end,
                          "%.5f s", ImGuiSliderFlags_AlwaysClamp))
    target = value;
  const int last = navigation.LastFrame();
  int frame = navigation.FrameAt(value);
  ImGui::SetNextItemWidth(-1);
  if (ImGui::SliderInt("##frame", &frame, 0, last, "第 %d 帧  /  60 Hz",
                       ImGuiSliderFlags_AlwaysClamp))
    target = frame / DebugTimeline::kFps;
  JumpButton("回开头", 0, target);
  NextButton("-1 秒");
  JumpButton("-1 秒", std::max(0., t - 1), target);
  NextButton("+1 秒");
  JumpButton("+1 秒", std::min(duration, t + 1), target);
  ImGui::TextDisabled("左右逐帧    上下切镜头    PgUp / PgDn 切场次");
}
}  // namespace anydiva
