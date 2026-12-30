# macOS 桌面预设使用呈现通知控制实播排队。关闭时沿用未经修改的 bgfx。
option(ANYDIVA_METAL_PRESENT "Use Metal presentation callbacks for playback pacing and sync traces" OFF)
if(NOT ANYDIVA_METAL_PRESENT)
  return()
endif()
if(NOT CMAKE_SYSTEM_NAME STREQUAL "Darwin" OR BGFX_AMALGAMATED)
  message(FATAL_ERROR "ANYDIVA_METAL_PRESENT requires macOS and BGFX_AMALGAMATED=OFF")
endif()

# bgfx 的公共 API 没有提供 drawable。在构建目录生成锁定版本的单个翻译单元，
# 在 submit 结束、flip 释放主窗口 drawable 之前注册回调。帧号取自当前 Frame，
# 避免在异步 flip 时将下一帧的编号归给当前画面。离屏预热不参与呈现。
function(anydiva_metal_present)
  set(original "${BGFX_DIR}/src/renderer_mtl.cpp")
  set(traced "${CMAKE_CURRENT_BINARY_DIR}/metal-present/renderer_mtl.cpp")
  set(platform_dir "${CMAKE_CURRENT_SOURCE_DIR}/src/platform")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${original}")
  file(READ "${original}" renderer)
  set(anchor "m_gpuTimer.addHandlers(m_commandBuffer, _render->m_frameNum);")
  string(FIND "${renderer}" "${anchor}" first)
  string(FIND "${renderer}" "${anchor}" last REVERSE)
  if(first LESS 0 OR NOT first EQUAL last)
    message(FATAL_ERROR "Unexpected bgfx Metal renderer layout at ${anchor}")
  endif()
  set(observe [=[
if (!_render->m_flush)
{
    auto* chain = m_mainFrameBuffer.m_swapChain;
    ::anydiva::platform::MetalPresentTrace::Observe(
        _render->m_frameNum, chain ? chain->m_drawable : nullptr);
}
]=])
  string(REPLACE "${anchor}" "${observe}${anchor}" renderer "${renderer}")
  file(CONFIGURE OUTPUT "${traced}"
    CONTENT "#include \"metal_present.h\"\n${renderer}" @ONLY)
  set_source_files_properties("${original}" TARGET_DIRECTORY bgfx
    PROPERTIES HEADER_FILE_ONLY ON)
  set_source_files_properties("${traced}" TARGET_DIRECTORY bgfx
    PROPERTIES INCLUDE_DIRECTORIES "${BGFX_DIR}/src;${platform_dir}")
  set_source_files_properties("${platform_dir}/metal_present.mm" TARGET_DIRECTORY bgfx
    PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
  set_target_properties(bgfx PROPERTIES OBJCXX_STANDARD 20 OBJCXX_STANDARD_REQUIRED ON)
  target_sources(bgfx PRIVATE "${traced}" "${platform_dir}/metal_present.mm")
  target_compile_definitions(diva_desktop PUBLIC ANYDIVA_METAL_PRESENT=1)
endfunction()
anydiva_metal_present()
