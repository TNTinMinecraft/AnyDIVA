#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string_view>

#include <imgui_internal.h>

#include "actors/assets.h"
#include "debug/playback_debug.h"
#include "effects/effects.h"
#include "gameplay/hud.h"
#include "gameplay/rhythm.h"
#include "pipeline/pipeline.h"
#include "resources/rom.h"

namespace {
using namespace anydiva;
namespace fs = std::filesystem;

// 统一将失败原因传回 CTest，发布构建中也保留全部检查。
void Check(bool ok, const char* message) {
  if (!ok)
    throw std::runtime_error(message);
}

struct Ui {
  PlaybackDebug debug;
  fs::path directory;
  std::string output;
  bool open = true;
  double target = -1;

  // 新建进程独占的临时目录。仅使用 ImGui CPU 绘图数据，不开 SDL 窗口、GPU 或声卡。
  Ui()
      : directory(fs::temp_directory_path() /
                  ("AnyDIVA-debug-ui-" +
                   std::to_string(std::chrono::steady_clock::now()
                                      .time_since_epoch()
                                      .count()))) {
    Check(fs::create_directory(directory),
          "Could not reserve a private directory");
    ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = {1480, 980};
    io.DeltaTime = 1.f / 60;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasVtxOffset;
    unsigned char* pixels;
    int w, h;
    io.Fonts->GetTexDataAsRGBA32(&pixels, &w, &h);
    debug.dock = 2;
  }

  // 只清理本次成功创建的目录，失败时不碰用户存档或运行时截图目录。
  ~Ui() {
    ImGui::DestroyContext();
    std::error_code ignored;
    fs::remove_all(directory, ignored);
  }

  // 使用播放器相同的页签 ID 栈。激活控件时先提交一帧，再用 ImGui 导航命令触发按钮。
  // 只在需要检查只读字段时启用文本日志，其他帧保留正常的列表裁剪。
  void Draw(int tab, const auto& panel, const char* button = nullptr,
            bool log = false) {
    for (int pass = button ? 0 : 1; pass <= 1; ++pass) {
      debug.tab = tab;
      target = -1;
      ImGui::NewFrame();
      if (log)
        ImGui::LogToBuffer();
      Check(debug.begin(open), "Debug window was not created");
      ImGui::PushID(debug.tab);
      panel();
      if (!pass)
        ImGui::ActivateItemByID(ImGui::GetID(button));
      ImGui::PopID();
      if (log) {
        output = ImGui::GetCurrentContext()->LogBuffer.c_str();
        ImGui::LogFinish();
      }
      ImGui::End();
      ImGui::Render();
      Check(open && ImGui::GetDrawData()->TotalVtxCount > 0,
            "Empty debug frame");
    }
  }

  // 检查只读内容，避免将空页或回退占位误报为通过。
  bool Contains(std::string_view text) const {
    return output.find(text) != std::string::npos;
  }
};

// 时间、事件和 DSC 均以音乐起点为零，读写权限分别覆盖 MV 与演奏。
void CheckTimeline(Ui& ui, const ChartTimeline& timeline) {
  auto& d = ui.debug;
  d = PlaybackDebug{};
  d.dock = 2;
  d.navigation.Collect(timeline, 160.);
  double time = 9.7;
  bool allow_seek = true;
  auto events = [&] { d.Events(time, allow_seek, ui.target, true); };
  auto position = [&] {
    d.Position(time, 160., ui.target);
    events();
  };
  ui.Draw(12, position, "设置 A");
  Check(d.navigation.a == time, "A lost sub-frame precision");
  ui.Draw(12, position, "添加书签");
  ui.Draw(12, position, "添加书签");
  Check(d.navigation.bookmarks == std::vector<double>({time}),
        "Duplicate bookmark");
  time += 2. / 60;
  ui.Draw(12, position, "设置 B");
  Check(d.navigation.b == time, "B lost sub-frame precision");
  ui.Draw(12, position, "循环");
  Check(d.navigation.loop && ui.target == 9.7,
        "Enabling a paused loop at B must seek A");
  ui.Draw(12, position, "跳到 B");
  Check(ui.target == time, "Seek B");
  ui.Draw(12, position, "跳到 A");
  Check(ui.target == 9.7, "Seek A");
  ui.Draw(12, position, "清除区间");
  Check(!d.navigation.loop && d.navigation.a == 0 && d.navigation.b == 160,
        "Clear range");
  ui.Draw(12, position, "清空书签");
  Check(d.navigation.bookmarks.empty(), "Clear bookmarks");
  ui.Draw(12, position, "回开头");
  Check(ui.target == 0, "Rewind");
  ui.Draw(12, position, "+1 秒");
  Check(ui.target == time + 1, "Forward one second");
  ui.Draw(5, events, "上一事件");
  Check(ui.target >= 0 && ui.target < time, "Previous event");
  ui.Draw(5, events, "下一事件");
  Check(ui.target > time, "Next event");
  ui.Draw(5, events, "切镜自动暂停");
  ui.Draw(5, events, "切场自动暂停");
  Check(d.navigation.scene && d.navigation.cut, "Missing breakpoints");
  allow_seek = false;
  ui.Draw(5, events, "上一事件");
  Check(ui.target < 0, "Gameplay event jump");
  ui.Draw(5, events, "切场自动暂停");
  Check(d.navigation.scene, "Gameplay modified breakpoints");
  auto script = [&] { d.dsc.Draw(timeline, time, allow_seek, ui.target); };
  ui.Draw(7, script, "下一组");
  Check(ui.target < 0, "Gameplay DSC jump");
  allow_seek = true;
  ui.Draw(7, script, "上一组");
  Check(ui.target >= 0 && ui.target < time, "Previous DSC time group");
  ui.Draw(7, script, "下一组");
  Check(ui.target > time, "Next DSC time group");
  time = 140;
  ui.Draw(7, script);
  time = 0;
  ui.Draw(7, script, nullptr, true);
  Check(ui.Contains(timeline.branch == 1 ? "通常分支" : "成功分支"),
        "DSC branch label");
  Check(ui.Contains("场次 ") && ui.Contains("镜头 ") &&
            ui.Contains(timeline.script.name),
        "DSC scene / camera context");
  // 通过输入框定位真实字节偏移。查询省略前导零，追加非法字符后不得保留上次结果。
  char query[32]{};
  std::snprintf(query, sizeof(query), "0x%X",
                unsigned(timeline.script.commands.front().offset));
  ui.Draw(7, script, "##dscQuery");
  ImGui::GetIO().AddInputCharactersUTF8(query);
  ui.Draw(7, script, nullptr, true);
  Check(ui.Contains("1 条"), "DSC byte-offset filter");
  ImGui::GetIO().AddInputCharactersUTF8("x");
  ui.Draw(7, script, nullptr, true);
  Check(ui.Contains("没有匹配的指令"),
        "Malformed DSC offset reused cached rows");
  ImGui::ClearActiveID();
}

// 窗口、看板和 CSV 录制互相独立。使用实际的 ImGui 控件和窗口状态验证。
void CheckWindows(Ui& ui) {
  auto& d = ui.debug;
  auto& io = ImGui::GetIO();
  const auto display = io.DisplaySize;
  const auto performance = [&] { d.Performance(ui.directory, 1, true); };
  ui.Draw(9, performance);
  auto* panel = ImGui::FindWindowByName("###PlaybackDebug");
  Check(panel && panel->HasCloseButton &&
            !(panel->Flags & (ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove)),
        "Expected a regular movable debug window");
  ImGui::SetWindowPos(panel, {30, 60});
  ImGui::SetWindowSize(panel, {500, 370});
  ui.Draw(9, performance);
  Check(panel->Pos.x == 30 && panel->Pos.y == 60 && panel->Size.x == 500 &&
            panel->Size.y == 370,
        "Debug window reset user position or size");
  io.DisplaySize = {380, 270};
  ui.Draw(9, performance);
  Check(panel->Pos.x >= 0 && panel->Pos.x + panel->Size.x <= io.DisplaySize.x &&
            panel->Pos.y >= 0 && panel->Pos.y + panel->Size.y <= io.DisplaySize.y,
        "Small screen clipped the debug window");
  io.DisplaySize = display;
  ImGui::SetWindowSize(panel, {640, 700});
  ui.Draw(9, [&] { d.Performance(ui.directory, 1, false); }, nullptr, true);
  Check(!ui.Contains("MV 性能看板"), "MV dashboard enabled for rhythm play");
  ui.Draw(9, performance, "记录性能");
  ui.Draw(9, performance, "MV 性能看板");
  Check(!d.record && d.show_dashboard && d.frames.empty(),
        "Dashboard depends on CSV recording");
  d.HideTools();
  for (int i = 0; i < 100; ++i)
    d.frame_rate.Push(i == 0 ? 50.f : 20.f);
  for (int i = 0; i < 2; ++i) {
    ImGui::NewFrame();
    ImGui::LogToBuffer();
    d.Dashboard();
    ui.output = ImGui::GetCurrentContext()->LogBuffer.c_str();
    ImGui::LogFinish();
    ImGui::Render();
  }
  auto* board = ImGui::FindWindowByName("###MvFrameRate");
  Check(!panel->Active && board && board->Active &&
            (board->Flags & ImGuiWindowFlags_NoInputs) == ImGuiWindowFlags_NoInputs &&
            ui.Contains("FPS") && ui.Contains("50.0") &&
            ui.Contains("1% Low") && ui.Contains("20.0"),
        "Hidden debug window interfered with the read-only dashboard");
  ui.Draw(9, performance, "MV 性能看板");
  Check(!d.show_dashboard, "Cannot disable dashboard");
  d = PlaybackDebug{};
}

// 采样数据是固定数值，用于检查小数点、CSV 列序和导出失败时的用户反馈。
void CheckPerformance(Ui& ui) {
  auto& d = ui.debug;
  d.frames.push_back({.125,
                      16.7f,
                      3.5f,
                      1,
                      2,
                      3,
                      4,
                      5,
                      12.7,
                      .25,
                      {.125f, .25f, .375f, .5f, .625f, .75f, .875f, 17, 2}});
  d.Finish(.25, 100, {9, 9});
  Check(!d.frames.back().complete,
        "Unrelated frame modified performance history");
  d.Finish(.125, 16.25f, {.0625f, 1.75f});
  d.Finish(.125, 100, {9, 9});
  auto file = ui.directory / "debug-pv832.csv";
  ui.Draw(9, [&] { d.Performance(ui.directory, 832, true); }, "导出 CSV");
  Check(d.notice.starts_with("已导出"), "CSV feedback");
  std::ifstream in(file);
  std::string head, row;
  std::getline(in, head);
  std::getline(in, row);
  in.close();
  Check(
      head == "time,frame_ms,gpu_ms,scene_draws,draws,triangles,textures,buffers,working_set_mib,gpu_memory_mib,"
              "stage_ms,stage_upload_ms,actor_ms,scene_ms,video_ms,aet_ms,foreground_ms,aet_draws,aet_cpu_layers,"
              "imgui_submit_ms,bgfx_frame_ms" &&
          row.starts_with("0.125000,16.250000,") &&
          row.ends_with(
              ",3.500000,1,2,3,4,5,12.700000,0.250000,0.125000,0.250000,0.375000,0.500000,"
              "0.625000,0.750000,0.875000,17,2,0.062500,1.750000"),
      "CSV format");
  // 已存在的普通文件不可作父目录。
  ui.Draw(9, [&] { d.Performance(file, 832, true); }, "导出 CSV");
  Check(d.notice.starts_with("导出失败"), "Failed CSV reported success");
  bool failed = false;
  try {
    d.Save(ui.directory);
  } catch (const std::runtime_error&) {
    failed = true;
  }
  Check(failed, "Capture silently ignored an invalid destination");
}

// 通过真实控件检查播放命令、相机、灯光、图层和渲染工具，不启动图形后端。
void CheckControls(Ui& ui) {
  auto& d = ui.debug;
  bool pipeline = false, lyrics = true, fixed = false;
  PlaybackDebug::Action action{};
  auto controls = [&] {
    action = d.Controls(false, false, pipeline, lyrics, fixed);
  };
  ui.Draw(0, controls, nullptr, true);
  for (auto page : {"播放", "骨骼", "镜头", "光照", "图层", "事件", "资源",
                    "DSC", "叠加", "性能", "物理", "判定", "定位", "渲染"})
    Check(ui.Contains(page), "A debug tab is missing");
  ui.Draw(0, controls, "暂停");
  Check(action == PlaybackDebug::Action::kPause, "Pause command");
  ui.Draw(0, controls, "卡通着色 F2");
  Check(action == PlaybackDebug::Action::kStyle, "Style command");
  ui.Draw(0, controls, "歌词");
  Check(!lyrics, "Lyrics toggle");
  Renderer::CameraState c{};
  auto camera = [&] { d.Camera(c, fixed); };
  auto lights = [&] { d.Lights(c); };
  ui.Draw(2, camera, nullptr, true);
  Check(ui.Contains("没有相机数据"), "Stale camera");
  ui.Draw(3, lights, nullptr, true);
  Check(ui.Contains("没有灯光数据"), "Stale lights");
  c.valid = true;
  c.near_clip = .125f;
  c.lighting.exposure = 1.25f;
  ui.Draw(2, camera, "固定全景镜头", true);
  Check(fixed && ui.Contains("0.12500"), "Camera projection");
  ui.Draw(3, lights, nullptr, true);
  Check(ui.Contains("曝光 1.250") && ui.Contains("舞台灯光"), "Light state");
  PipelineSettings settings;
  Check(settings.Skin(false) && !settings.Skin(true),
        "Initial FT/MM skin paths");
  d.Layers(settings, 8, true);
  Check(settings.Skin(true) && settings.Skin(false), "MM toggle modified FT");
  d.Layers(settings, 8, true);
  Check(!settings.Skin(true) && settings.Skin(false),
        "Failed to restore independent MM path");
  settings.reflect = settings.dof = 1;
  ui.Draw(4, [&] { d.Layers(settings); }, nullptr, true);
  Check(ui.Contains("材质细节") && ui.Contains("视频贴图"),
        "Missing layer controls");
  for (int i : {7, 11})
    d.Layers(settings, i);
  Check(settings.reflect == 2 && settings.dof == 2, "Disable reflection/DOF");
  for (int i : {7, 11, 18, 19, 20})
    d.Layers(settings, i);
  Check(
      settings.reflect == 1 && settings.dof == 1 && !settings.movie_textures &&
          !settings.automatic && !settings.detail,
      "Layer shortcut did not restore forced modes or toggle extended layers");
  ui.Draw(8, [&] { d.Overlays(); }, "调试叠加层");
  Check(d.overlay, "Overlay toggle");
  ui.Draw(13, [&] { d.RenderTools(pipeline); }, "像素放大镜 Ctrl+F12");
  ui.Draw(13, [&] { d.RenderTools(pipeline); }, "图形管线与缓冲区 Ctrl+F4");
  Check(d.magnifier && pipeline, "Render tool windows");
}

// MV 定位按钮即使被程序直接激活，也不得访问首组前或末组后的迭代器。
void CheckJudgement(Ui& ui, const ChartTimeline& timeline) {
  auto chart = RhythmChart::Read(timeline.script, timeline.branch);
  Check(chart.groups.size() > 1, "PV832 has no rhythm groups");
  RhythmHud hud(timeline);
  double t = chart.groups.front().hit - 1;
  auto preview = [&] { hud.InspectMv(t, ui.target); };
  ui.Draw(11, preview, "上一组");
  Check(ui.target < 0, "Read before first rhythm group");
  ui.Draw(11, preview, "下一组");
  Check(ui.target == std::max(0., chart.groups.front().hit),
        "First rhythm group");
  t = chart.groups.back().hit + 1;
  for (auto button : {"下一组", "定位到生成时刻"}) {
    ui.Draw(11, preview, button);
    Check(ui.target < 0, "Read past last rhythm group");
  }
  RhythmGame game(std::move(chart), 0, false);
  int offset = 0;
  ui.Draw(11, [&] { hud.Inspect(game, 0, 0, offset); }, nullptr, true);
  Check(ui.Contains("实时判定") && ui.Contains("计分明细"),
        "Gameplay judgement details");
}

// 采样本机原始骨架和物理报告，验证线框开关、相机背面剔除与资源页。
void CheckRig(Ui& ui, const Rom& rom) {
  const auto* original = rom.Find(739);
  Check(original && original->Choose(), "Missing PV739");
  auto song = original->ForChart(*original->Choose());
  auto timeline = ChartTimeline::Load(song.Choose()->path);
  auto& d = ui.debug;
  Actors actors(rom, song, timeline, "");
  actors.Sample(114.5);
  Check(actors.VisibleSlots() == 0x3fu, "PV739 six-actor pose is missing");
  ShowEffects effects;
  ui.Draw(
      6, [&] { d.Resources(song, effects, nullptr, &actors, 0, false); },
      nullptr, true);
  Check(ui.Contains("物理链") && ui.Contains("DSC") && ui.Contains("OGG"),
        "ROM references or physics missing");
  d.rig.SetPreset(true);
  ui.Draw(1, [&] { d.rig.Skeleton(actors); }, nullptr, true);
  Check(ui.Contains("IK 末端偏差"), "Missing IK report");
  // 这场演出的根节点高约 131 米。将六人测试视口对准第一位角色，独立检查相机深度约定。
  rig::RigFrame first;
  Check(actors.Inspect(0, first, false), "Missing root transform");
  const float height = rig::Pos(first.world[0]).y;
  std::array<float, 16> vp{.1f, 0, 0, 0, 0, .1f,           0,   0,
                           0,   0, 0, 0, 0, -height * .1f, .5f, 1};
  int vertices = 0;
  bool homogeneous = true;
  auto physics = [&] {
    d.rig.Physics(actors);
    d.rig.Overlay(actors, vp.data(), 0, 0, 1280, 720, homogeneous);
    const auto& draw = *ImGui::GetBackgroundDrawList();
    vertices = draw.VtxBuffer.Size;
    // 六人线框可能超过 16 位索引上限，检查 ImGui 是否为后续段生成了顶点偏移。
    if (sizeof(ImDrawIdx) == 2 && vertices > 65535)
      Check(std::any_of(draw.CmdBuffer.begin(), draw.CmdBuffer.end(),
                        [](const ImDrawCmd& cmd) {
                          return cmd.VtxOffset > 0 && cmd.ElemCount > 0;
                        }),
            "Missing vertex offset for large overlay");
  };
  ui.Draw(10, physics, "关闭物理叠加");
  Check(vertices > 0, "Missing joint overlay");
  const int skeleton = vertices;
  ui.Draw(10, physics, "全部角色物理");
  Check(vertices > skeleton, "Missing collision wires");
  vp[15] = -1;
  ui.Draw(10, physics);
  Check(!vertices, "Behind-camera overlay was submitted");
  vp[15] = 1;
  // z = -0.5 在 OpenGL 范围内，在 D3D/Vulkan 的远平面以外。
  vp[14] = -.5f;
  ui.Draw(10, physics);
  Check(vertices > skeleton, "OpenGL clipped valid negative depth");
  homogeneous = false;
  ui.Draw(10, physics);
  Check(!vertices, "D3D/Vulkan accepted negative depth");
  vp[14] = .5f;
  ui.Draw(10, physics);
  Check(vertices > skeleton, "D3D/Vulkan rejected in-range depth");
  ui.Draw(10, physics, "关闭物理叠加");
  Check(vertices > skeleton,
        "All actors button did not select the other five slots");
  d.rig.SetPreset(false);
  ui.Draw(10, physics);
  Check(!vertices, "Disabled rig still submitted geometry");
}

// 1280×720 的演出画面置于更大窗口中。核对每个控件确实增加背景顶点，同时验证黑边与开区间。
void CheckGuides(Ui& ui) {
  auto& debug = ui.debug;
  debug = PlaybackDebug{};
  const ImVec2 origin{80, 100}, size{1280, 720};
  int vertices = 0;
  auto panel = [&] {
    debug.Overlays();
    auto* list = ImGui::GetBackgroundDrawList();
    const int start = list->VtxBuffer.Size;
    debug.guides.Draw(origin, size);
    vertices = list->VtxBuffer.Size - start;
    debug.guides.Position(origin, size);
  };
  ui.Draw(8, panel);
  Check(!debug.overlay && !vertices, "Guides should be off by default");
  for (const char* control : {"三分线", "安全框", "中心点"}) {
    const int before = vertices;
    ui.Draw(8, panel, control);
    Check(debug.overlay && vertices > before, "Guide did not add geometry");
  }
  ui.Draw(8, panel, "鼠标坐标");
  Check(debug.guides.mouse, "Mouse coordinate tool not active");
  auto locate = [&](float x, float y) {
    ImGui::GetIO().AddMousePosEvent(x, y);
    ui.Draw(8, panel, nullptr, true);
  };
  locate(720, 460);
  Check(ui.Contains("ROM 960.0, 540.0") && ui.Contains("谱面 240.00, 136.00"),
        "Guide center conversion");
  locate(80, 100);
  Check(ui.Contains("ROM 0.0, 0.0") && ui.Contains("谱面 0.00, 0.00"),
        "Guide origin");
  for (auto p :
       {ImVec2{79, 100}, ImVec2{80, 99}, ImVec2{1360, 460}, ImVec2{720, 820}}) {
    locate(p.x, p.y);
    Check(ui.Contains("鼠标在演出画面外") && !ui.Contains("ROM "),
          "Guide accepted a black bar");
  }
  debug.ToggleTool(false, true);
  Check(!debug.overlay && debug.guides.Lines(), "F12 lost the guide selection");
}
}  // namespace

// 无参验证窗口和性能看板，传入 ROM 时再按分支检查实际脚本。
int main(int argc, char** argv) try {
  Check(argc <= 2, "Usage: debug_ui_test [rom]");
  Ui ui;
  CheckWindows(ui);
  if (argc == 1)
    return 0;
  auto rom = Rom::Open(argv[1]);
  for (int branch : {1, 2}) {
    auto timeline =
        ChartTimeline::Load(rom.root / "script/pv_832_easy.dsc", branch);
    CheckTimeline(ui, timeline);
    if (branch == 1) {
      CheckControls(ui);
      CheckGuides(ui);
      CheckPerformance(ui);
      CheckJudgement(ui, timeline);
      CheckRig(ui, rom);
    }
  }
  std::cout
      << "Debug UI: 14 tabs, two PV832 branches, guides, judgement bounds, PV739 six-actor overlays and CSV "
         "checks passed\n";
} catch (const std::exception& error) {
  std::cerr << "Debug UI: " << error.what() << '\n';
  return 1;
}
