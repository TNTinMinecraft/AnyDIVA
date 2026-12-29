#include <algorithm>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <stdexcept>

#include <bx/math.h>

#include "pipeline/contour.h"
#include "pipeline/state.h"

namespace anydiva {
using namespace pipeline_detail;

// 仅在导出画面时复制 GPU 纹理。连同当帧的写指针和时刻一起入队，避免异步回读错位。
void Pipeline::Impl::CaptureMeter(const std::string& path) {
  if (!measure || !target[kMeter].draws ||
      bgfx::getRendererType() == bgfx::RendererType::Noop)
    return;
  if (!bgfx::isTextureValid(0, false, 1, Format::RGBA16F,
                            BGFX_TEXTURE_BLIT_DST | BGFX_TEXTURE_READ_BACK))
    return;
  auto copy =
      bgfx::createTexture2D(MeterSample::kWidth, 1, false, 1, Format::RGBA16F,
                            BGFX_TEXTURE_BLIT_DST | BGFX_TEXTURE_READ_BACK);
  if (!bgfx::isValid(copy))
    return;
  auto& s = readings.emplace_back();
  s.copy = copy;
  s.path =
      std::filesystem::path(reinterpret_cast<const char8_t*>(path.c_str())) +=
      ".meter.csv";
  s.exposure = params.exposure * opt.brightness;
  s.automatic = params.auto_exposure;
  s.heads = head_data;
  s.scale = skin_scale;
  s.amount = skin_amount;
  bgfx::TextureRegion src, dst;
  s.times = meter_times;
  src.init(target[history].tex, 0, 0, MeterSample::kWidth, 1);
  dst.init(copy, 0, 0, MeterSample::kWidth, 1);
  bgfx::blit(kPresent, dst, src);
  // read 要求完整 mip。
  dst.init(copy);
  s.fence = bgfx::read(dst, s.data.data());
}

void Pipeline::Impl::FinishReadings(uint32_t index) {
  while (!readings.empty() && int32_t(index - readings.front().fence) >= 0) {
    auto& s = readings.front();
    const float value = ExposureHistory::Average(
        [&](int slot) { return bx::fromHalf<float>(s.data[4 * slot]); });
    const float multiplier = ExposureFactor(s.exposure, s.automatic, value);
    std::ofstream out(s.path);
    out << "meter,exposure,effective,skinScale,skinAmount,slot,x,y,dy,weight\n";
    for (int i = 0; i < 4; ++i) {
      out << value << ',' << s.exposure << ',' << multiplier << ',' << s.scale
          << ',' << s.amount << ',' << i;
      for (auto v : s.heads[i])
        out << ',' << v;
      out << '\n';
    }
    // 将环形历史按时间顺序输出。保留物理槽号以便与原版逐格比较。
    auto history_path = s.path;
    history_path.replace_extension().replace_extension(".history.csv");
    std::ofstream trace(history_path);
    trace << "slot,seconds,meter\n" << std::setprecision(12);
    const float cursor = bx::fromHalf<float>(s.data[1]);
    if (!(cursor >= 0 && cursor < MeterSample::kWidth))
      throw std::runtime_error("Invalid exposure history cursor");
    const int next = int(cursor);
    for (int i = 0; i < MeterSample::kWidth; ++i) {
      const auto slot = (next + i) % MeterSample::kWidth;
      // 每段都是半精度可精确表示的整数。先校验范围再转换，避免非法回读值越界。
      const auto digit = [](uint16_t bits) {
        const float value = bx::fromHalf<float>(bits);
        if (!(value >= 0 && value < kStampBase && std::trunc(value) == value))
          throw std::runtime_error("Invalid exposure history digit");
        return size_t(value);
      };
      const size_t stamp = digit(s.data[4 * slot + 2]) +
                           kStampBase * digit(s.data[4 * slot + 3]);
      if (!s.times || stamp >= s.times->size())
        throw std::runtime_error("Invalid exposure history timestamp");
      trace << slot << ',' << (*s.times)[stamp] << ','
            << bx::fromHalf<float>(s.data[4 * slot]) << '\n';
    }
    bgfx::destroy(s.copy);
    readings.pop_front();
  }
}

void Pipeline::QueueMeterCapture(const std::string& path) {
  if (p_->target[kPresent].draws)
    p_->CaptureMeter(path);
}

void Pipeline::Log(const std::string& path) const {
  if (!p_->target[kPresent].draws)
    return;
  std::ofstream out(std::filesystem::path(reinterpret_cast<const char8_t*>(
                        path.c_str())) += ".passes.csv");
  if (!out)
    throw std::runtime_error("Could not write pipeline log");
  out << "view,pass,width,height,submits,msaa,exposure,dofDistance,dofRatio,active,emitted,skipped,waterSurfaces,contacts,field,rawNpr,shadowOff,stageHidden,characterLightness,contourThreshold,contourScale,contourDepth\n";
  for (int id = 1; id < kCount; ++id) {
    auto& t = p_->target[id];
    auto frame = id == kWeatherFx    ? &p_->weather
                 : id == kSplashFx   ? &p_->splash
                 : id == kParticleFx ? &p_->particles
                                     : nullptr;
    if (t.name)
      out << id << ',' << t.name << ',' << t.width << ',' << t.height << ','
          << t.draws << ','
          << (UsesSceneSamples(static_cast<View>(id)) ? p_->msaa : 1) << ','
          << p_->params.exposure << ',' << p_->params.dof_distance << ','
          << p_->params.dof_ratio << ',' << (frame ? frame->active : 0) << ','
          << (frame ? frame->emitted : 0) << ',' << (frame ? frame->skipped : 0)
          << ',' << (id == kSplashFx ? p_->water_draws : 0) << ','
          << (id == kSplashFx ? p_->contacts : 0) << ','
          << p_->params.script.field << ',' << p_->params.script.npr_type << ','
          << p_->params.script.shadow_off << ','
          << p_->params.script.stage_hidden << ','
          << p_->params.character_lightness << ',' << std::setprecision(9)
          << (id == kContour ? p_->contour_threshold : 0.f) << ','
          << (id == kContour ? ContourScale(p_->focal_scale) : 0.f) << ','
          << std::setprecision(6)
          << (id == kContour ? (p_->UsesContourDepth() ? "D32F" : "auxW") : "")
          << '\n';
  }
}

void Pipeline::QualityUi() {
  p_->opt.aa = std::clamp(p_->opt.aa, 0, 2);
  p_->opt.scale = std::clamp(p_->opt.scale, 0, 2);
  ImGui::Combo("抗锯齿 F6", &p_->opt.aa, "MLAA\0FXAA\0关闭\0");
  ImGui::Combo("超采样 F5", &p_->opt.scale, "1x\0开 1.5x\0开 2x\0");
  if (p_->target[kPresent].name) {
    ImGui::Text("内部 %d x %d    输出 %d x %d    MSAA %dx", p_->w, p_->h,
                p_->out_w, p_->out_h, p_->msaa);
    if (p_->scale < p_->opt.scale)
      ImGui::TextDisabled("大尺寸缓冲区受限，已降低实际倍率");
  }
}

void Pipeline::FrameComplete(uint32_t index) {
  p_->FinishReadings(index);
  if (p_->read_frame && int32_t(index - p_->read_frame) >= 0) {
    p_->read_frame = 0;
    p_->pixel = p_->pending_pixel;
    p_->probe_x = p_->reading_x;
    p_->probe_y = p_->reading_y;
  }
}

void Pipeline::Magnify(bool& open) {
  auto display = ImGui::GetIO().DisplaySize;
  ImGui::SetNextWindowPos({display.x - 12, 12}, ImGuiCond_FirstUseEver, {1, 0});
  if (ImGui::Begin("像素放大镜  Ctrl+F12", &open,
                   ImGuiWindowFlags_AlwaysAutoResize)) {
    if (!p_->target[kPresent].draws || p_->out_w < 17 || p_->out_h < 17)
      ImGui::TextDisabled("当前没有 3D 输出");
    else {
      auto tex = p_->target[p_->final_view].tex;
      ImVec2 mouse = ImGui::GetMousePos();
      const bool inside = mouse.x >= p_->x && mouse.x < p_->x + p_->out_w &&
                          mouse.y >= p_->y && mouse.y < p_->y + p_->out_h;
      if (!ImGui::IsWindowHovered() && ImGui::IsMouseClicked(1))
        p_->held_pixel = !p_->held_pixel;
      if (!p_->held_pixel && !ImGui::IsWindowHovered()) {
        p_->cursor_x = inside ? int(mouse.x) - p_->x : p_->out_w / 2;
        p_->cursor_y = inside ? int(mouse.y) - p_->y : p_->out_h / 2;
      }
      int x = p_->cursor_x, y = p_->cursor_y;
      ImGui::Text("3D   (%d, %d)   %s", x, y,
                  p_->held_pixel ? "已锁定" : "右键锁定");
      auto uv = [&](int a, int b) {
        return ImVec2(float(a) / p_->out_w,
                      float(p_->flip ? p_->out_h - b : b) / p_->out_h);
      };
      int l = std::clamp(x - 8, 0, p_->out_w - 17),
          t = std::clamp(y - 8, 0, p_->out_h - 17);
      ImVec2 origin = ImGui::GetCursorScreenPos();
      ImGui::Image((ImTextureID(tex.idx) + 1) | 0x50000u, {238, 238}, uv(l, t),
                   uv(l + 17, t + 17));
      auto d = ImGui::GetWindowDrawList();
      for (int k = 1; k < 17; ++k) {
        d->AddLine({origin.x + 14 * k, origin.y},
                   {origin.x + 14 * k, origin.y + 238}, 0x46000000);
        d->AddLine({origin.x, origin.y + 14 * k},
                   {origin.x + 238, origin.y + 14 * k}, 0x46000000);
      }
      ImVec2 a{origin.x + 14 * (x - l), origin.y + 14 * (y - t)};
      d->AddRect(a, {a.x + 14, a.y + 14}, 0xff11e2ff, 0, 0, 2);
      if (p_->probe_x >= 0)
        ImGui::Text("(%d,%d)  #%02X%02X%02X  A %u", p_->probe_x, p_->probe_y,
                    p_->pixel[0], p_->pixel[1], p_->pixel[2], p_->pixel[3]);
      else
        ImGui::TextDisabled("读取 RGBA ...");
      if (!p_->read_frame &&
          bgfx::getRendererType() != bgfx::RendererType::Noop) {
        if (!bgfx::isValid(p_->probe_pixel))
          p_->probe_pixel = bgfx::createTexture2D(
              1, 1, false, 1, Format::RGBA8,
              BGFX_TEXTURE_BLIT_DST | BGFX_TEXTURE_READ_BACK);
        if (bgfx::isValid(p_->probe_pixel)) {
          // The cursor is in output coordinates. Map it to the
          // selected texture so SSAA magnification reads the same
          // pixel that is visible after the resolve pass.
          const auto& source = p_->target[p_->final_view];
          const int sx = std::clamp(
              int((int64_t(x) * source.width) / std::max(1, p_->out_w)), 0,
              source.width - 1);
          const int sy_out = std::clamp(
              int((int64_t(y) * source.height) / std::max(1, p_->out_h)), 0,
              source.height - 1);
          const int sy = p_->flip ? source.height - 1 - sy_out : sy_out;
          bgfx::TextureRegion src, dst;
          src.init(tex, uint16_t(sx), uint16_t(sy), 1, 1);
          dst.init(p_->probe_pixel);
          bgfx::blit(kPresent, dst, src);
          p_->reading_x = x;
          p_->reading_y = y;
          p_->read_frame = bgfx::read(dst, p_->pending_pixel.data());
        }
      }
    }
  }
  ImGui::End();
}

void Pipeline::Inspect(bool& open) {
  auto size = ImGui::GetIO().DisplaySize;
  auto& targets = p_->target;
  auto image = [&](TextureId tex, float w, float h) {
    ImGui::Image((ImTextureID(tex.idx) + 1) | 0x10000u, {w, h},
                 {0, p_->flip ? 1.f : 0.f}, {1, p_->flip ? 0.f : 1.f});
  };
  if (p_->overview && targets[kPresent].name) {
    ImGui::SetNextWindowPos({8, 8}, ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize({size.x - 16, size.y - 16},
                             ImGuiCond_FirstUseEver);
    if (ImGui::Begin("渲染缓冲区  /  Ctrl+F4", &open)) {
      if (ImGui::SmallButton("返回通道列表"))
        p_->overview = false;
      ImGui::SameLine();
      ImGui::Text(
          "%s    RGBA16F + D32F    %d x %d    %s    点击图像查看单个通道",
          bgfx::getRendererName(bgfx::getRendererType()), p_->w, p_->h,
          p_->toon ? "NPR" : "FT");
      float row = std::max(90.f, ImGui::GetContentRegionAvail().y / 3 - 38);
      if (ImGui::BeginTable(
              "Buffers", 3,
              ImGuiTableFlags_Borders | ImGuiTableFlags_SizingStretchSame)) {
        auto tile = [&](View id, const char* label, bool auxiliary = false) {
          auto& t = targets[id];
          ImGui::TableNextColumn();
          ImGui::Text("%s    %d x %d", label, t.width, t.height);
          float avail = ImGui::GetContentRegionAvail().x;
          float width = std::min(avail, row * t.width / t.height);
          ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (avail - width) * .5f);
          image(auxiliary ? t.aux : t.tex, width, width * t.height / t.width);
          if (ImGui::IsItemClicked()) {
            p_->selected = id;
            p_->show_aux = auxiliary;
            p_->overview = false;
          }
        };
        if (p_->shadows) {
          tile(kShadowV, "角色阴影深度");
          tile(kShadowStage, "舞台阴影与遮罩");
        } else
          tile(targets[kHalf].name ? kHalf : kOpaque, "场景色");
        if (p_->reflections)
          tile(kMirrorBlur, "镜面反射");
        else if (p_->sss)
          tile(kScatter, "角色预绘制");
        else
          tile(kTone, "色调映射");
        tile(kOpaque, "法线与角色遮罩", true);
        tile(kOpaque, "HDR 场景");
        if (p_->outline)
          tile(kContour, "轮廓特征");
        else if (p_->sss)
          tile(kScatterBlur, "皮肤散射");
        else
          tile(kTone, "色调映射");
        if (p_->dof)
          tile(kFocus, "景深合成");
        else if (p_->outline)
          tile(kOutline, "轮廓与透明合成");
        else
          tile(kTone, "色调映射");
        if (p_->opt.bloom && targets[kGlowV].name)
          tile(kGlowV, "泛光");
        else
          tile(kOpaque, "高动态范围");
        if (targets[kEdges].name)
          tile(kEdges, "MLAA 边缘");
        else
          tile(kTone, "色调映射");
        tile(p_->final_view, "最终画面");
        ImGui::EndTable();
      }
    }
    ImGui::End();
    return;
  }
  float width = std::min(565.f, size.x / 2 - 18);
  ImGui::SetNextWindowPos({size.x - width - 12, 12}, ImGuiCond_FirstUseEver);
  ImGui::SetNextWindowSize({width, std::min(820.f, size.y - 118)},
                           ImGuiCond_FirstUseEver);
  if (!ImGui::Begin("图形管线  /  Ctrl+F4", &open)) {
    ImGui::End();
    return;
  }
  if (!targets[kPresent].draws) {
    ImGui::TextWrapped(
        "当前画面没有 3D 场景。视频、AET 和界面直接绘制到窗口。");
    ImGui::End();
    return;
  }
  auto& o = p_->opt;
  auto& params = p_->params;
  int count = 0;
  for (const auto& t : targets)
    count += t.draws > 0;
  ImGui::Text("%s   %d x %d   MSAA %dx   %d 通道   %d 次提交",
              bgfx::getRendererName(bgfx::getRendererType()), p_->w, p_->h,
              p_->msaa, count, Submissions());
  if (ImGui::BeginTabBar("Render tabs")) {
    if (ImGui::BeginTabItem("通道预览")) {
      auto select = [&](View id, bool auxiliary = false) {
        p_->selected = id;
        p_->show_aux = auxiliary;
      };
      if (!targets[p_->selected].name)
        select(kTone);
      if (ImGui::SmallButton("最终画面"))
        select(p_->final_view);
      ImGui::SameLine();
      if (ImGui::SmallButton("HDR"))
        select(kOpaque);
      ImGui::SameLine();
      if (ImGui::SmallButton("法线和遮罩"))
        select(kOpaque, true);
      ImGui::SameLine();
      if (ImGui::SmallButton("缓冲区总览"))
        p_->overview = true;
      auto& selected = targets[p_->selected];
      float avail = ImGui::GetContentRegionAvail().x;
      float height =
          std::min(std::max(80.f, ImGui::GetContentRegionAvail().y * .49f),
                   avail * selected.height / selected.width);
      float width = std::min(avail, height * selected.width / selected.height);
      ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (avail - width) * .5f);
      auto tex = p_->show_aux ? selected.aux : selected.tex;
      image(tex, width, height);
      ImGui::Text("%s   %d x %d",
                  p_->show_aux ? "Normals / character mask" : selected.name,
                  selected.width, selected.height);
      if (ImGui::BeginTable("bgfx views", 3,
                            ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
                                ImGuiTableFlags_ScrollY |
                                ImGuiTableFlags_Resizable,
                            {0, -1})) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("bgfx View");
        ImGui::TableSetupColumn("分辨率", ImGuiTableColumnFlags_WidthFixed,
                                115);
        ImGui::TableSetupColumn("提交", ImGuiTableColumnFlags_WidthFixed, 62);
        ImGui::TableHeadersRow();
        for (int i = 1; i < kCount; ++i) {
          auto& t = targets[i];
          if (!t.name)
            continue;
          ImGui::TableNextRow();
          ImGui::TableSetColumnIndex(0);
          if (i == kPresent)
            ImGui::TextDisabled("%s", t.name);
          else if (ImGui::Selectable(t.name, p_->selected == i,
                                     ImGuiSelectableFlags_SpanAllColumns))
            select(View(i));
          ImGui::TableSetColumnIndex(1);
          ImGui::Text("%d x %d", t.width, t.height);
          ImGui::TableSetColumnIndex(2);
          ImGui::Text("%d", t.draws);
        }
        ImGui::EndTable();
      }
      ImGui::EndTabItem();
    }
    if (ImGui::BeginTabItem("图形设置")) {
      ImGui::SeparatorText("几何与光照");
      ImGui::Checkbox("环境光照 IBL", &o.ibl);
      ImGui::SameLine();
      ImGui::Checkbox("法线和高光", &o.detail);
      ImGui::SameLine();
      ImGui::Checkbox("投影", &o.shadow);
      ImGui::SameLine();
      ImGui::Checkbox("距离雾", &o.fog);
      ImGui::Checkbox("角色", &o.characters);
      ImGui::SameLine();
      ImGui::Checkbox("道具", &o.props);
      ImGui::SameLine();
      ImGui::Checkbox("舞台视频贴图", &o.movie_textures);
      ImGui::Checkbox("NPR 轮廓", &o.contour);
      ImGui::SameLine();
      ImGui::Checkbox(p_->toon ? "MM 皮肤散射 SSS" : "FT 皮肤散射 SSS",
                      &o.Skin(p_->toon));
      if (ImGui::IsItemHovered())
        ImGui::SetTooltip(
            "MM 开启时使用 NPR1 和 2048 阴影图，关闭时使用 nonsss 和 1024 阴影图。");
      if (p_->shadows)
        ImGui::Text("指数阴影 ESM   %d × %d    投射批次 %u", p_->shadow_size,
                    p_->shadow_size, unsigned(p_->target[kShadow].draws));
      if (p_->toon &&
          ImGui::Checkbox("MM 第二灯光槽 (b9)", &o.alternate_lighting))
        ResetExposure();
      ImGui::Checkbox("FT 舞台 HDR 顶点色", &o.vertex_hdr);
      if (ImGui::IsItemHovered())
        ImGui::SetTooltip(
            "关闭后将舞台顶点色限制到 0 至 2，便于对照 C# 截图。");
      ImGui::SliderFloat("轮廓强度", &o.ink, 0, 1, "%.2f");
      ImGui::Combo("平面反射", &o.reflect, "跟随舞台\0强制开启\0关闭\0");
      ImGui::SeparatorText("后处理");
      ImGui::Combo("景深", &o.dof, "跟随镜头\0手动\0关闭\0");
      if (o.dof == 1)
        ImGui::SliderFloat("对焦距离", &o.focus, .1f, 30.f);
      ImGui::Checkbox("泛光", &o.bloom);
      ImGui::SameLine();
      ImGui::Checkbox("自动曝光", &o.automatic);
      ImGui::SameLine();
      ImGui::NewLine();
      QualityUi();
      ImGui::Checkbox("镜头光晕", &o.lens);
      ImGui::SliderFloat("泛光强度", &o.glow, 0, 2.f, "%.2f");
      ImGui::SliderFloat("曝光倍率", &o.brightness, .1f, 3, "%.2f");
      int cadence = o.meter_hz / 30;
      if (ImGui::Combo("测光频率", &cadence,
                       "跟随绘制帧\0上限 30 Hz\0上限 60 Hz\0"))
        o.meter_hz = cadence * 30;
      if (ImGui::IsItemHovered())
        ImGui::SetTooltip(
            "亮度历史保存 32 次采样。仅限制测光，画面与动作照常更新。");
      if (ImGui::Button("还原默认值"))
        o = PipelineSettings{};
      ImGui::EndTabItem();
    }
    if (ImGui::BeginTabItem(
            "舞台特效", nullptr,
            p_->inspect_fx ? ImGuiTabItemFlags_SetSelected : 0)) {
      p_->inspect_fx = false;
      auto controls = [&](const char* name, bool& enabled, const FxFrame& f,
                          View pass) {
        ImGui::Checkbox(name, &enabled);
        ImGui::SameLine();
        ImGui::Text(
            "活动 %d    粒子 %d    提交 %d    跳过 %d", f.active, f.emitted,
            targets[pass].draws +
                (pass == kParticleFx ? targets[kParticleCutout].draws : 0),
            f.skipped);
        if (!f.label.empty())
          ImGui::TextWrapped("%s", f.label.c_str());
      };
      controls("粒子", o.particles, p_->particles, kParticleFx);
      auto& stats = p_->particle_stats;
      ImGui::Text("资源包 %d    效果 %d    发射器 %d    曲线 %d    贴图 %d",
                  stats.banks, stats.effects, stats.emitters, stats.curves,
                  stats.images);
      ImGui::Text("触发 %d    解析失败 %d    缺图 %d    未解析 %d", stats.cues,
                  stats.errors, stats.missing_textures, stats.unresolved);
      ImGui::Separator();
      controls("天气", o.weather, p_->weather, kWeatherFx);
      ImGui::Separator();
      controls("水面与水花", o.water, p_->splash, kSplashFx);
      if (p_->water_uv[1] > 0) {
        ImGui::Text("水面绘制 %d    足底接触 %d    波纹梯度与高度 (12x)",
                    p_->water_draws, p_->contacts);
        ImGui::Image(p_->waves.Id() | 0x20000u, {256, 256});
      }
      ImGui::EndTabItem();
    }
    if (ImGui::BeginTabItem("原始参数")) {
      ImGui::Text("模式  %s    光照  %s", p_->toon ? "NPR" : "FT",
                  p_->params.character.loaded ? "ROM" : "默认");
      ImGui::Text("场次 %d  R %d  轮廓 %s  角色亮度 %.3f", params.script.field,
                  params.script.npr_type, p_->outline ? "开" : "关",
                  params.character_lightness);
      ImGui::Text("脚本  舞台隐藏 %d  投影关闭 %d  相机模糊 %d  TOON %.2f",
                  params.script.stage_hidden, params.script.shadow_off,
                  params.script.camera_blur, params.script.toon_gain);
      if (p_->resident)
        ImGui::Text("IBL  %s   ADP  %s",
                    p_->resident->file.filename().string().c_str(),
                    params.additional_light ? "开启" : "关闭");
      ImGui::Text("景深  距离 %.3f  范围 %.3f  模糊 %.3f  比例 %.3f",
                  params.dof_distance, params.dof_range, params.dof_fuzz,
                  params.dof_ratio);
      ImGui::Text("曝光 %.2f  伽马 %.2f  饱和度 %.2f  曲线 %d", params.exposure,
                  params.gamma, params.saturation, params.tone_map);
      auto line = [](const char* key, const RGB& v) {
        ImGui::Text("%s    %.3f   %.3f   %.3f", key, v[0], v[1], v[2]);
      };
      line("投影方向", params.shadow_direction);
      line("环境光", params.shadow_ambient);
      line("泛光强度", params.bloom_intensity);
      line("高斯宽度", params.bloom_sigma);
      line("颜色增益", params.tone_scale);
      line("颜色偏移", params.tone_offset);
      ImGui::Text("雾  %.1f - %.1f   密度 %.2f", params.depth_fog.start,
                  params.depth_fog.end, params.depth_fog.density);
      ImGui::Text("舞台反射配置  %s", params.reflection ? "开启" : "关闭");
      ImGui::EndTabItem();
    }
    ImGui::EndTabBar();
  }
  ImGui::End();
}

}  // namespace anydiva
