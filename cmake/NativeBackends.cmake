# 在加入 SDL3 和 bgfx 之前选择桌面后端。只配置宿主系统提供的开发包。
set(ANYDIVA_NATIVE_BACKENDS "auto" CACHE STRING
    "Unix desktop backends to enable (auto, x11 or wayland)")
set_property(CACHE ANYDIVA_NATIVE_BACKENDS PROPERTY STRINGS auto x11 wayland)
option(ANYDIVA_REQUIRE_NATIVE_BACKENDS
       "Fail Unix desktop configuration when no native display backend is available" ON)
if(NOT UNIX OR APPLE OR ANDROID OR EMSCRIPTEN)
  set(BGFX_WITH_WAYLAND OFF CACHE BOOL "Use Wayland backend" FORCE)
  return()
endif()
if(NOT ANYDIVA_NATIVE_BACKENDS MATCHES "^(auto|x11|wayland)$")
  message(FATAL_ERROR "ANYDIVA_NATIVE_BACKENDS must be auto, x11 or wayland")
endif()

# 即使 SDL 只使用 Wayland，当前 bgfx.cmake 仍链接 X11::X11 和 OpenGL::GL。
find_package(X11 QUIET)
find_package(OpenGL QUIET)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  # 上游 Vulkan 后端同时编译 Xlib、XCB 和 Wayland 的 surface 接口。
  find_path(ANYDIVA_XCB_INCLUDE_DIR xcb/xcb.h HINTS "${X11_xcb_INCLUDE_PATH}")
endif()
if(NOT TARGET X11::X11 OR NOT TARGET OpenGL::GL OR
   (CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT ANYDIVA_XCB_INCLUDE_DIR))
  set(_bgfx_requirement
      "bgfx requires X11, OpenGL and (on Linux) XCB headers, even with Wayland.")
  if(ANYDIVA_REQUIRE_NATIVE_BACKENDS)
    message(FATAL_ERROR "${_bgfx_requirement}")
  else()
    message(WARNING "${_bgfx_requirement}")
  endif()
endif()

set(_use_x11 OFF)
if(NOT ANYDIVA_NATIVE_BACKENDS STREQUAL "wayland")
  if(X11_FOUND AND X11_Xext_INCLUDE_PATH AND X11_Xext_LIB)
    set(_use_x11 ON)
  elseif(ANYDIVA_NATIVE_BACKENDS STREQUAL "x11")
    message(FATAL_ERROR "ANYDIVA_NATIVE_BACKENDS=x11 requires X11 and Xext development packages")
  endif()
endif()

find_package(PkgConfig QUIET)
set(_use_wayland OFF)
if(NOT ANYDIVA_NATIVE_BACKENDS STREQUAL "x11")
  # 与 SDL3 的 CheckWayland 保持一致。协议生成器在构建主机上运行。
  if(PkgConfig_FOUND)
    pkg_check_modules(ANYDIVA_WAYLAND QUIET
      wayland-client>=1.18 wayland-egl wayland-cursor egl xkbcommon>=0.5.0)
    find_program(WAYLAND_SCANNER NAMES wayland-scanner NO_CMAKE_FIND_ROOT_PATH)
    if(ANYDIVA_WAYLAND_FOUND AND WAYLAND_SCANNER)
      set(_use_wayland ON)
    endif()
  endif()
  if(ANYDIVA_NATIVE_BACKENDS STREQUAL "wayland" AND NOT _use_wayland)
    message(FATAL_ERROR
      "ANYDIVA_NATIVE_BACKENDS=wayland requires pkg-config, wayland-scanner, "
      "wayland-client>=1.18, wayland-egl, wayland-cursor, egl and xkbcommon>=0.5.0")
  endif()
endif()
if(ANYDIVA_REQUIRE_NATIVE_BACKENDS AND NOT _use_x11 AND NOT _use_wayland)
  message(FATAL_ERROR "No SDL3 display backend is available. Install Xext or the Wayland development tools and libraries.")
endif()
set(SDL_X11 ${_use_x11} CACHE BOOL "Use X11 video driver" FORCE)
set(SDL_WAYLAND ${_use_wayland} CACHE BOOL "Use Wayland video driver" FORCE)
set(BGFX_WITH_WAYLAND ${_use_wayland} CACHE BOOL "Use Wayland backend" FORCE)

# SDL3 默认开启的 X11 扩展在缺少开发包时会中断配置。基础 X11 仍能
# 独立使用，按 FindX11 的检测结果启用扩展，允许调用者强制指定选项。
if(_use_x11)
  function(anydiva_x11_extension option component)
    if(NOT DEFINED SDL_X11_${option} AND NOT X11_${component}_FOUND)
      set(SDL_X11_${option} OFF PARENT_SCOPE)
      message(STATUS "AnyDIVA SDL3 X11: ${component} extension unavailable")
    endif()
  endfunction()
  anydiva_x11_extension(XCURSOR Xcursor)
  # CMake 3.28 的 FindX11 尚未探测 Xdbe。它与 Xext 一同提供。
  find_path(ANYDIVA_XDBE_INCLUDE_DIR X11/extensions/Xdbe.h
    HINTS "${X11_Xext_INCLUDE_PATH}" ${X11_INCLUDE_DIR})
  if(NOT DEFINED SDL_X11_XDBE AND NOT ANYDIVA_XDBE_INCLUDE_DIR)
    set(SDL_X11_XDBE OFF)
  endif()
  anydiva_x11_extension(XINPUT Xi)
  anydiva_x11_extension(XFIXES Xfixes)
  anydiva_x11_extension(XRANDR Xrandr)
  anydiva_x11_extension(XSCRNSAVER Xss)
  anydiva_x11_extension(XSHAPE Xshape)
  anydiva_x11_extension(XSYNC XSync)
  anydiva_x11_extension(XTEST Xtst)
endif()

# 不覆盖 pkg_check_modules 的 *_FOUND 缓存，重复配置时仍能读取上一次的成功结果。
function(anydiva_sdl_audio driver package)
  set(enabled OFF)
  if(PkgConfig_FOUND)
    pkg_check_modules(ANYDIVA_${driver} QUIET "${package}")
    if(ANYDIVA_${driver}_FOUND)
      set(enabled ON)
    endif()
  endif()
  set(SDL_${driver} ${enabled} CACHE BOOL "Use ${driver} audio driver" FORCE)
endfunction()
anydiva_sdl_audio(ALSA alsa)
anydiva_sdl_audio(PIPEWIRE libpipewire-0.3>=0.3.44)
anydiva_sdl_audio(PULSEAUDIO libpulse>=0.9.15)
anydiva_sdl_audio(JACK jack)
message(STATUS
  "AnyDIVA Unix backends: X11=${SDL_X11}, Wayland=${SDL_WAYLAND}, "
  "ALSA=${SDL_ALSA}, PipeWire=${SDL_PIPEWIRE}, PulseAudio=${SDL_PULSEAUDIO}, JACK=${SDL_JACK}")
