set(ANYDIVA_VPX_ROOT "" CACHE PATH "Target libvpx prefix")
set(ANYDIVA_VPX_INCLUDE_DIR "" CACHE PATH "Override the libvpx include directory")
set(ANYDIVA_VPX_LIBRARY "" CACHE FILEPATH "Override the libvpx library file")

if(ANDROID AND NOT ANYDIVA_VPX_ROOT AND NOT ANYDIVA_VPX_INCLUDE_DIR AND NOT ANYDIVA_VPX_LIBRARY)
  include("${CMAKE_CURRENT_LIST_DIR}/AndroidVpx.cmake")
  return()
endif()

# 只把用户指定的路径写入缓存。切换前缀后重新查找，避免复用旧工具链的库。
set(_vpx_root "${ANYDIVA_VPX_ROOT}")
if(MINGW)
  include(CheckCSourceCompiles)
  check_c_source_compiles("#include <crtdefs.h>
    #if !defined(_UCRT) || !defined(__x86_64__)
    #error Not UCRT64
    #endif
    int main(void) {return 0;}" ANYDIVA_UCRT64)
endif()
if(MINGW AND ANYDIVA_UCRT64 AND NOT _vpx_root AND
   NOT ANYDIVA_VPX_INCLUDE_DIR AND NOT ANYDIVA_VPX_LIBRARY)
  FetchContent_MakeAvailable(libvpx)
  set(_vpx_root "${libvpx_SOURCE_DIR}/ucrt64")
  set(_vpx_package "${libvpx_SOURCE_DIR}/libvpx.tar.zst")
  # MSYS2 包还包含 DLL 和工具，播放器只需要静态库和解码头文件。
  if(NOT EXISTS "${_vpx_root}/include/vpx/vp8dx.h" OR
     "${_vpx_package}" IS_NEWER_THAN "${_vpx_root}/lib/libvpx.a")
    file(ARCHIVE_EXTRACT INPUT "${_vpx_package}" DESTINATION "${libvpx_SOURCE_DIR}"
         PATTERNS ucrt64/include/vpx ucrt64/lib/libvpx.a TOUCH)
  endif()
endif()

set(_vpx_search)
if(_vpx_root)
  set(_vpx_search PATHS "${_vpx_root}" NO_DEFAULT_PATH)
  if(ANDROID)
    # 显式提供的目标库前缀位于构建机上，不应再拼接 NDK sysroot。
    list(APPEND _vpx_search NO_CMAKE_FIND_ROOT_PATH)
  endif()
endif()
if(ANYDIVA_VPX_INCLUDE_DIR)
  set(_vpx_include "${ANYDIVA_VPX_INCLUDE_DIR}")
else()
  find_path(_vpx_include vpx/vp8dx.h ${_vpx_search} PATH_SUFFIXES include NO_CACHE)
endif()
if(ANYDIVA_VPX_LIBRARY)
  set(_vpx_library "${ANYDIVA_VPX_LIBRARY}")
else()
  find_library(_vpx_library NAMES vpx libvpx ${_vpx_search}
    PATH_SUFFIXES "lib/${CMAKE_LIBRARY_ARCHITECTURE}" lib lib64 NO_CACHE)
  if(CMAKE_SYSTEM_NAME STREQUAL "Darwin" AND _vpx_library)
    # 在同一个安装前缀内优先静态库，避免 .app 依赖构建机的 Homebrew 路径。
    cmake_path(GET _vpx_library PARENT_PATH _vpx_dir)
    if(EXISTS "${_vpx_dir}/libvpx.a")
      set(_vpx_library "${_vpx_dir}/libvpx.a")
    endif()
  endif()
endif()
if(NOT EXISTS "${_vpx_include}/vpx/vp8dx.h" OR
   NOT EXISTS "${_vpx_include}/vpx/vpx_decoder.h" OR
   NOT EXISTS "${_vpx_library}" OR IS_DIRECTORY "${_vpx_library}")
  message(FATAL_ERROR
    "libvpx is required for the player. Install the target development package, "
    "set ANYDIVA_VPX_ROOT or provide ANYDIVA_VPX_INCLUDE_DIR and ANYDIVA_VPX_LIBRARY.")
endif()
message(STATUS "AnyDIVA libvpx: ${_vpx_library}")
add_library(vpx UNKNOWN IMPORTED)
set_target_properties(vpx PROPERTIES
  IMPORTED_LOCATION "${_vpx_library}"
  INTERFACE_INCLUDE_DIRECTORIES "${_vpx_include}")
if(MINGW)
  # Older UCRT import libraries expose _setjmp under its intrinsic name.
  check_c_source_compiles("#include <setjmp.h>
    #ifndef _setjmp
    #error Native _setjmp
    #endif
    int main(void) {return 0;}" ANYDIVA_INTRINSIC_SETJMP)
  if(ANYDIVA_INTRINSIC_SETJMP)
    target_link_options(vpx INTERFACE "-Wl,-u,__imp___intrinsic_setjmp,--defsym,__imp__setjmp=__imp___intrinsic_setjmp")
  endif()
endif()
