# 配置时由 FetchContent 按需取源码。单独运行 cmake -P 时只准备可转移的归档。
if(CMAKE_SCRIPT_MODE_FILE)
  cmake_minimum_required(VERSION 3.24)
  option(ANYDIVA_DESKTOP "Also prefetch desktop sources" ON)
  option(ANYDIVA_DESKTOP_PROBE_ONLY "Only prefetch SDL3 and bgfx" OFF)
  option(ANYDIVA_PREFETCH_UCRT64 "Include the MinGW UCRT64 libvpx package" ${WIN32})
  option(ANYDIVA_PREFETCH_ANDROID "Include sources for the Android player" OFF)
  if(ANYDIVA_PREFETCH_ANDROID)
    set(ANYDIVA_DESKTOP ON)
  endif()
else()
  include(FetchContent)
endif()
cmake_path(GET CMAKE_CURRENT_LIST_DIR PARENT_PATH _anydiva_root)
set(ANYDIVA_ARCHIVE_DIR "${_anydiva_root}/deps" CACHE PATH
    "Optional mirror of pinned source archives")
option(ANYDIVA_OFFLINE "Only use archives from ANYDIVA_ARCHIVE_DIR" OFF)

function(anydiva_archive archive url sha256)
  set(local "${ANYDIVA_ARCHIVE_DIR}/${archive}")
  cmake_path(ABSOLUTE_PATH local NORMALIZE)
  if(CMAKE_SCRIPT_MODE_FILE)
    if(EXISTS "${local}")
      file(SHA256 "${local}" actual)
      if(actual STREQUAL sha256)
        message(STATUS "Verified ${archive}")
        return()
      endif()
    endif()
    if(ANYDIVA_OFFLINE)
      message(FATAL_ERROR "Missing archive or SHA-256 mismatch: ${local}")
    endif()
    message(STATUS "Downloading ${archive}")
    cmake_path(GET local PARENT_PATH parent)
    file(MAKE_DIRECTORY "${parent}")
    file(DOWNLOAD "${url}" "${local}.part" EXPECTED_HASH "SHA256=${sha256}"
         TLS_VERIFY ON INACTIVITY_TIMEOUT 60)
    file(RENAME "${local}.part" "${local}")
    return()
  endif()

  # 本地镜像与网络下载都必须通过相同的校验。保留旧版 deps 下的归档名。
  if(EXISTS "${local}" OR ANYDIVA_OFFLINE)
    set(url "${local}")
  endif()
  cmake_path(GET archive STEM name)
  string(TOLOWER "${name}" name)
  # 不自动执行上游 CMakeLists，调用方按各目标的选项显式加入子目录。
  FetchContent_Declare(${name}
    URL "${url}" URL_HASH "SHA256=${sha256}" TLS_VERIFY ON INACTIVITY_TIMEOUT 60
    SOURCE_SUBDIR _anydiva_source_only ${ARGN})
endfunction()

function(anydiva_github path repository revision sha256)
  anydiva_archive("${path}.tar.gz"
    "https://codeload.github.com/${repository}/tar.gz/${revision}" "${sha256}")
endfunction()

# Android Java、C++ 和 APK 内的许可声明使用同一份 SDL 归档。
if(NOT CMAKE_SCRIPT_MODE_FILE OR ANYDIVA_DESKTOP OR ANYDIVA_SDL_JAVA_DIR)
  set(_sdl_tag release-3.4.22)
  anydiva_github(sdl3 libsdl-org/SDL ${_sdl_tag}
    57f2e10625fcc9190e3393d1c28dc9162e86c72414c50fff679d3e3c3519c349)
endif()
if(CMAKE_SCRIPT_MODE_FILE AND ANYDIVA_SDL_JAVA_DIR)
  # Kotlin 和 Android Studio 按包名从注册的源码根查找 SDLActivity。
  # 仅移动本次从已校验归档解出的文件，重复执行时直接覆盖同名源文件。
  set(_package org/libsdl/app)
  set(_java SDL-${_sdl_tag}/android-project/app/src/main/java/${_package})
  set(_patterns "${_java}/*.java")
  if(ANYDIVA_SDL_ASSETS_DIR)
    set(_license "SDL-${_sdl_tag}/LICENSE.txt")
    list(APPEND _patterns "${_license}")
  endif()
  file(ARCHIVE_EXTRACT INPUT "${ANYDIVA_ARCHIVE_DIR}/sdl3.tar.gz"
    DESTINATION "${ANYDIVA_SDL_JAVA_DIR}" PATTERNS ${_patterns})
  if(NOT EXISTS "${ANYDIVA_SDL_JAVA_DIR}/${_java}/SDLActivity.java")
    message(FATAL_ERROR "Missing SDL3 Java sources in ${_java}")
  endif()
  file(MAKE_DIRECTORY "${ANYDIVA_SDL_JAVA_DIR}/${_package}")
  file(GLOB _files RELATIVE "${ANYDIVA_SDL_JAVA_DIR}/${_java}"
    "${ANYDIVA_SDL_JAVA_DIR}/${_java}/*.java")
  foreach(_file IN LISTS _files)
    file(RENAME "${ANYDIVA_SDL_JAVA_DIR}/${_java}/${_file}"
                "${ANYDIVA_SDL_JAVA_DIR}/${_package}/${_file}")
  endforeach()
  if(ANYDIVA_SDL_ASSETS_DIR)
    file(MAKE_DIRECTORY "${ANYDIVA_SDL_ASSETS_DIR}")
    file(RENAME "${ANYDIVA_SDL_JAVA_DIR}/${_license}"
                "${ANYDIVA_SDL_ASSETS_DIR}/SDL3.txt")
  endif()
  return()
endif()

if(NOT ANYDIVA_DESKTOP_PROBE_ONLY)
  # 归档读取器。zlib 由目标工具链提供，deps/cpk 随项目源码维护。
  anydiva_github(KKdLib korenkonder/KKdLib af9365eb2cb29742d75ec8c6beb6115d09837676
    b7609133e0946813b126ec2e6fa0284d12aa76c09f0c16a41696b5c5ca256f95)
  anydiva_github(libdeflate ebiggers/libdeflate v1.23
    1ab18349b9fb0ce8a0ca4116bded725be7dcbfa709e19f6f983d99df1fb8b25f)
  # 官方发布包包含生成文件。固定发布页提供的 SHA-256。
  anydiva_archive(mbedtls.tar.bz2
    "https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-3.6.8/mbedtls-3.6.8.tar.bz2"
    bc54b818e87f49c0b3281dd85d24adaede0e63b4e822e3fbd49c005a38b9595b)
  # 预下载同时准备 libc++ 工具链可能需要的浮点解析头。
  anydiva_github(fast_float fastfloat/fast_float v8.0.2
    e14a33089712b681d74d94e2a11362643bd7d769ae8f7e7caefe955f57f7eacd)
  if(CMAKE_SCRIPT_MODE_FILE AND NOT ANYDIVA_DESKTOP)
    return()
  endif()
endif()

# 独立 shaderc 与播放器必须使用同一套 bgfx 接口和工具。
anydiva_github(engine bkaradzic/bgfx.cmake bde764cb5c705241fb9cb1bab22cc9e7327e61cb
  8413ae2c14d713ccbeb88fe5ef7af95f2f64600f9bfa34707439d0c10e5055f4)
anydiva_github(engine/bx bkaradzic/bx 48c6256c69b6e365357ff5d7c05dbafe91ad7b9a
  c405d024c9dc11c5bbe8227c073b33f2d927ffc57927a6489283905172231e58)
anydiva_github(engine/bimg bkaradzic/bimg 8ac8ecf85671fb4923bf8e4ca53c1af38563298a
  9b294fc76ca5adef5cadb72bc3a8a1b58d333735a2dfd79ef8ff3ec29978e8d6)
anydiva_github(engine/bgfx bkaradzic/bgfx 991098b5e9bd56d09c09c8d97ed144b098557d86
  f4151c2b454d8aa18ddf878be7348ca713bab38ecf87bf400e1807749a1ac9e0)

if(ANYDIVA_DESKTOP_PROBE_ONLY)
  return()
endif()
anydiva_github(imgui ocornut/imgui v1.91.9b
  8e1bbc76c71d74fef2fb85db7e7ca8eba13d6a86623c54992b60162db554ffdb)
anydiva_github(stb nothings/stb f0569113c93ad095470c54bf34a17b36646bbbb5
  4d05c96640ae3a8cbdafdad8d344b50ce610802f78aee80154acdb8e266282e0)

if(ANDROID OR ANYDIVA_PREFETCH_ANDROID)
  anydiva_github(vpxsrc webmproject/libvpx refs/tags/v1.16.0
    7a479a3c66b9f5d5542a4c6a1b7d3768a983b1e5c14c60a9396edc9b649e015c)
endif()

if(NOT CMAKE_SCRIPT_MODE_FILE OR ANYDIVA_PREFETCH_UCRT64)
  anydiva_archive(libvpx.tar.zst
    "https://repo.msys2.org/mingw/ucrt64/mingw-w64-ucrt-x86_64-libvpx-1.16.0-1-any.pkg.tar.zst"
    6da58830b5dc82a64e7a0b597e597f2ee47ec2d9fda461159f2c91545b5533e8
    DOWNLOAD_NO_EXTRACT TRUE DOWNLOAD_NAME libvpx.tar.zst)
endif()
