# 使用上游构建规则生成 ARM64 指令分派表，只编译播放器用到的 VP9 解码器。
if(NOT ANDROID_ABI STREQUAL "arm64-v8a" OR NOT CMAKE_HOST_UNIX)
  message(FATAL_ERROR
    "Building libvpx from source requires a POSIX host and arm64-v8a. "
    "Set ANYDIVA_VPX_ROOT to an Android libvpx installation for this ABI.")
endif()
FetchContent_MakeAvailable(vpxsrc)
find_program(ANYDIVA_VPX_PERL perl REQUIRED NO_CMAKE_FIND_ROOT_PATH)
set(_vpx_cc "aarch64-linux-android${ANDROID_PLATFORM_LEVEL}-clang")
set(_vpx_lib "${vpxsrc_BINARY_DIR}/libvpx.a")

# 编译器包装脚本自带 sysroot 和 API 等级。使用相对源码路径，避免 make 拆分工程路径中的空格。
file(RELATIVE_PATH _vpx_src "${vpxsrc_BINARY_DIR}" "${vpxsrc_SOURCE_DIR}")
set(_vpx_env "${CMAKE_COMMAND}" -E env "PATH=${ANDROID_TOOLCHAIN_ROOT}/bin:$ENV{PATH}")
add_custom_command(OUTPUT "${_vpx_lib}"
  COMMAND ${_vpx_env} CC=${_vpx_cc} CXX=${_vpx_cc}++ AS=${_vpx_cc} LD=${_vpx_cc}
          AR=llvm-ar STRIP=llvm-strip NM=llvm-nm RANLIB=llvm-ranlib
          "${_vpx_src}/configure" --target=arm64-android-gcc --enable-pic --enable-multithread
          --disable-vp8 --disable-vp9-encoder --disable-vp9-highbitdepth --disable-postproc
          --disable-webm-io --disable-libyuv --disable-examples --disable-tools
          --disable-docs --disable-unit-tests
  COMMAND ${_vpx_env} "${ANDROID_HOST_PREBUILTS}/bin/make" -j4 libvpx.a
  DEPENDS "${CMAKE_CURRENT_LIST_FILE}" "${CMAKE_CURRENT_LIST_DIR}/Dependencies.cmake"
          "${vpxsrc_SOURCE_DIR}/configure"
  WORKING_DIRECTORY "${vpxsrc_BINARY_DIR}"
  COMMENT "Building Android ARM64 libvpx (VP9 decoder)"
  VERBATIM)
add_custom_target(android_vpx DEPENDS "${_vpx_lib}")
add_library(vpx STATIC IMPORTED)
set_target_properties(vpx PROPERTIES IMPORTED_LOCATION "${_vpx_lib}"
  INTERFACE_INCLUDE_DIRECTORIES "${vpxsrc_SOURCE_DIR}")
add_dependencies(vpx android_vpx)
