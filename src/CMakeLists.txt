# 这里只登记工程自己的翻译单元。第三方库和平台依赖统一在上一级配置。
# 按所属目录显式列出文件，新增源码时需选择它使用的运行环境。

# 摘要实现与 Mbed TLS 对象在同一静态库内，调用方无须包含后端头文件。
target_sources(diva_archive PRIVATE platform/sha256.cc platform/resource_path.cc)

# 不把桌面目录选择器或对应的系统框架带入移动端与无窗口构建。
if(ANYDIVA_DESKTOP AND WIN32)
  target_sources(diva_core PRIVATE platform/directory_picker_win.cc)
  target_link_libraries(diva_core PRIVATE ole32 user32)
elseif(ANYDIVA_DESKTOP AND CMAKE_SYSTEM_NAME STREQUAL "Darwin")
  target_sources(diva_core PRIVATE platform/directory_picker_mac.mm)
  set_target_properties(diva_core PROPERTIES OBJCXX_STANDARD 20 OBJCXX_STANDARD_REQUIRED ON)
  target_compile_options(diva_core PRIVATE "$<$<COMPILE_LANGUAGE:OBJCXX>:-fobjc-arc>")
  find_library(ANYDIVA_APPKIT AppKit REQUIRED)
  target_link_libraries(diva_core PRIVATE "${ANYDIVA_APPKIT}")
else()
  target_sources(diva_core PRIVATE platform/directory_picker_stub.cc)
endif()

# 原始资源、脚本和模拟可在无窗口的工具、测试中复用。
target_sources(diva_core PRIVATE
  app/arguments.cc app/preferences.cc app/startup.cc
  platform/platform.cc platform/atomic_file.cc platform/runtime.cc
  resources/rom.cc resources/song_text.cc resources/song_backdrop.cc
  resources/song_availability.cc resources/mod_lyrics.cc
  resources/dsc.cc resources/dsc_projection.cc resources/dsc_sampling.cc
  resources/a3dc.cc resources/edit_camera_clock.cc
  debug/audit.cc
  menu/catalog_common.cc menu/menu_locale.cc menu/menu_font.cc menu/option_text.cc
  gameplay/rhythm.cc gameplay/rhythm_frame.cc gameplay/rhythm_hold.cc
  gameplay/rhythm_slide.cc
  gameplay/scores.cc gameplay/progression.cc
  scene/scene.cc scene/scene_mesh.cc scene/stage_clock.cc scene/stages.cc scene/lights.cc scene/ibl.cc
  scene/camera_angles.cc scene/view_camera.cc scene/render_params.cc
  actors/assets.cc actors/actor_rig.cc actors/model.cc actors/wardrobe.cc actors/costume.cc
  actors/props.cc actors/item_animation.cc actors/item_binding.cc
  actors/hand_items.cc actors/cast_effects.cc actors/ageage.cc
  actors/garment.cc actors/shirt.cc
  physics/physics.cc physics/opd.cc physics/osage_motion.cc physics/osage_force.cc
  physics/osage_profiles.cc
  physics/solver_common.cc physics/solver_runtime.cc physics/solver_setup.cc physics/solver_hair.cc
  physics/solver_force.cc physics/solver_finish.cc physics/osage_rotation.cc
  physics/solver_preparation.cc physics/solver_tail.cc physics/solver_transition.cc
  physics/solver_warmup.cc
  physics/solver_display.cc
  physics/cloth.cc physics/hair_constraints.cc physics/hair_stage.cc
  animation/motion.cc animation/motion_pose.cc animation/motion_decode.cc
  animation/motion_cut.cc animation/motion_face.cc
  sprites/sprites.cc sprites/sprites_aet.cc sprites/sprites_canvas.cc sprites/titles.cc
  sprites/lyrics.cc
  effects/effects.cc effects/particles.cc effects/particle_random.cc
  effects/weather.cc effects/water.cc
  pipeline/mip_chain.cc pipeline/particle_upload.cc
)

if(NOT TARGET diva_desktop)
  return()
endif()

# 共用 bgfx、SDL 和 ImGui 图形层。
target_sources(diva_desktop PRIVATE
  pipeline/imgui_bgfx.cc pipeline/texture.cc pipeline/render.cc pipeline/captions.cc pipeline/pipeline.cc pipeline/targets.cc
  pipeline/scene.cc pipeline/face_meter.cc pipeline/shadows.cc pipeline/materials.cc pipeline/geometry.cc pipeline/video.cc
  pipeline/effects.cc pipeline/lens.cc pipeline/post.cc pipeline/inspection.cc
  media/media.cc media/menu_audio.cc media/hitsound.cc
  app/arcade_slider.cc app/input.cc app/touch_pad.cc
  menu/rom_menu.cc menu/rom_menu_art.cc menu/rom_menu_input.cc menu/loading.cc
  menu/rom_menu_options.cc menu/option_menu.cc menu/key_assignment.cc
  pipeline/window_settings.cc media/audio_output.cc
  menu/rom_menu_front.cc menu/rom_menu_selector.cc
  menu/rom_custom.cc menu/rom_custom_art.cc menu/rom_custom_sound.cc
  menu/rom_custom_controls.cc
  menu/custom_preview.cc menu/shirt_editor.cc menu/library_custom.cc
  pipeline/custom_preview_gpu.cc
  menu/library.cc menu/catalog_covers.cc menu/library_catalog.cc menu/library_dialogs.cc menu/library_settings.cc
  menu/library_imgui.cc menu/cast_editor.cc menu/gallery.cc
  gameplay/hud.cc gameplay/hud_canvas.cc gameplay/hud_inspector.cc gameplay/hud_rom.cc
  debug/rig_debug.cc debug/playback_debug.cc debug/debug_dsc.cc
)

# 播放器负责组织渲染、输入、后台装载和 Live 操作。
if(ANYDIVA_DESKTOP)
  target_sources(AnyDIVA PRIVATE main.cc)
  set(player_target AnyDIVA)
else()
  set(player_target anydiva_catalog)
endif()
target_sources(${player_target} PRIVATE
  player/player.cc player/library_reload.cc player/playback_pacer.cc player/show.cc player/interaction.cc player/live_cast.cc player/branch.cc
  player/scene_upload.cc player/composition.cc player/overlay.cc player/diagnostics.cc
  player/capture.cc player/movie_result.cc
)
