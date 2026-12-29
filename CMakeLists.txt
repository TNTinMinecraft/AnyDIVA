cmake_minimum_required(VERSION 3.24)
project(AnyDIVA VERSION 0.1.0 LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
include(CTest)
if(MSVC)
  add_compile_options(/utf-8)
endif()

option(ANYDIVA_DESKTOP "Build the SDL2 + bgfx desktop player" ON)
set(ANYDIVA_SHADERC "" CACHE FILEPATH "Optional bgfx shaderc to regenerate embedded shaders in the build tree")
option(ANYDIVA_ROM_TESTS "Run integration tests against an extracted ROM" OFF)
option(ANYDIVA_REFERENCE_TESTS "Also compare local, offline motion, gameplay and physics fixtures" OFF)
set(ANYDIVA_REFERENCES "${CMAKE_CURRENT_SOURCE_DIR}/../divamegamix" CACHE PATH "Offline reference tables")
set(ANYDIVA_OPD_CSV "${CMAKE_CURRENT_SOURCE_DIR}/../SteamRomLoader/win-x64/audit-physics.csv" CACHE FILEPATH "Offline OPD audit")
set(ANYDIVA_ROM "${CMAKE_CURRENT_SOURCE_DIR}/../Steam_DLC/rom" CACHE PATH "Integration test input")
set(ZLIB_USE_STATIC_LIBS ON)
find_package(ZLIB REQUIRED)
set(LIBDEFLATE_BUILD_SHARED_LIB OFF CACHE BOOL "" FORCE)
set(LIBDEFLATE_BUILD_GZIP OFF CACHE BOOL "" FORCE)
add_subdirectory(deps/libdeflate EXCLUDE_FROM_ALL)
set(kk "${CMAKE_CURRENT_SOURCE_DIR}/deps/KKdLib")
# KKdLib accesses an MSVC-specific iterator field in its memory stream.
# Generate the portable equivalent without changing the downloaded tree.
file(READ "${kk}/io/memory_stream.cpp" kk_memory)
string(REPLACE "data.data._Ptr" "data.data.operator->()" kk_memory "${kk_memory}")
file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/memory_stream.cpp" CONTENT "${kk_memory}" @ONLY)
# 原始 CPK 与 FARC 在静态归档层读取。Windows 的标准算法使用系统 CNG。
add_library(diva_archive STATIC src/resources/archive.cc
  src/resources/asset_io.cc src/resources/camera_settings.cc
  src/resources/cpk_reader.cc src/resources/mod_plan.cc
  src/resources/cpk_index.cc deps/cpk/mml_cpk.cc
  ${kk}/default.cpp ${kk}/farc.cpp ${kk}/io/file_stream.cpp ${kk}/io/path.cpp
  ${kk}/io/stream.cpp "${CMAKE_CURRENT_BINARY_DIR}/memory_stream.cpp"
  ${kk}/deflate.cpp ${kk}/hash.cpp ${kk}/str_utils.cpp ${kk}/half_t.cpp ${kk}/prj/rijndael.cpp)
target_include_directories(diva_archive PRIVATE src deps ${kk} ${kk}/io deps/xxhash)
target_compile_definitions(diva_archive PRIVATE XXH_INLINE_ALL)
set_source_files_properties(src/resources/asset_io.cc src/resources/cpk_reader.cc
  src/resources/mod_plan.cc deps/cpk/mml_cpk.cc PROPERTIES COMPILE_DEFINITIONS "NOMINMAX;WIN32_LEAN_AND_MEAN")
target_link_libraries(diva_archive PRIVATE libdeflate_static ZLIB::ZLIB)
if(WIN32)
  target_link_libraries(diva_archive PRIVATE bcrypt)
endif()
if(MINGW)
  target_compile_options(diva_archive PRIVATE -Wno-multichar -maes -msse4.2 -fno-strict-aliasing)
endif()
set_source_files_properties(src/app/arguments.cc PROPERTIES COMPILE_DEFINITIONS "ANYDIVA_VERSION=\"${PROJECT_VERSION}\"")
# 资源与模拟层不依赖 SDL、ImGui 或显卡，在 CPU 参考测试中单独链接。
add_library(diva_core STATIC)
target_include_directories(diva_core PUBLIC src)
target_compile_definitions(diva_core PRIVATE ANYDIVA_HAS_ZLIB=1)
target_link_libraries(diva_core PUBLIC ZLIB::ZLIB diva_archive)
if(WIN32)
  target_link_libraries(diva_core PUBLIC shell32 ole32)
  target_compile_definitions(diva_core PUBLIC NOMINMAX WIN32_LEAN_AND_MEAN)
endif()
if(MINGW)
  add_link_options(-static -static-libgcc -static-libstdc++)
endif()

if(ANYDIVA_DESKTOP)
  add_library(vpx STATIC IMPORTED)
  set_target_properties(vpx PROPERTIES
    IMPORTED_LOCATION "${CMAKE_CURRENT_SOURCE_DIR}/deps/vpx/ucrt64/lib/libvpx.a"
    INTERFACE_INCLUDE_DIRECTORIES "${CMAKE_CURRENT_SOURCE_DIR}/deps/vpx/ucrt64/include")
  if(MINGW)
    # Older UCRT import libraries expose _setjmp under its intrinsic name.
    include(CheckCSourceCompiles)
    check_c_source_compiles("#include <setjmp.h>
      #ifndef _setjmp
      #error Native _setjmp
      #endif
      int main(void) {return 0;}" ANYDIVA_INTRINSIC_SETJMP)
    if(ANYDIVA_INTRINSIC_SETJMP)
      target_link_options(vpx INTERFACE "-Wl,-u,__imp___intrinsic_setjmp,--defsym,__imp__setjmp=__imp___intrinsic_setjmp")
    endif()
  endif()
  set(SDL_STATIC ON CACHE BOOL "" FORCE)
  set(SDL_SHARED OFF CACHE BOOL "" FORCE)
  set(SDL_TEST OFF CACHE BOOL "" FORCE)
  set(SDL_TESTS OFF CACHE BOOL "" FORCE)
  set(SDL_INSTALL OFF CACHE BOOL "" FORCE)
  set(SDL2_DISABLE_INSTALL ON CACHE BOOL "" FORCE)
  add_subdirectory(deps/sdl EXCLUDE_FROM_ALL)
  set(BGFX_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
  set(BGFX_BUILD_TOOLS OFF CACHE BOOL "" FORCE)
  set(BGFX_INSTALL OFF CACHE BOOL "" FORCE)
  set(BGFX_WITH_WAYLAND OFF CACHE BOOL "" FORCE)
  set(BGFX_CONFIG_VIDEO OFF CACHE BOOL "" FORCE)
  set(BGFX_CONFIG_MAX_VERTEX_BUFFERS 8192 CACHE STRING "" FORCE)
  set(BGFX_CONFIG_MAX_INDEX_BUFFERS 8192 CACHE STRING "" FORCE)
  set(BGFX_CONFIG_MAX_TEXTURES 4096 CACHE STRING "" FORCE)
  add_subdirectory(deps/engine EXCLUDE_FROM_ALL)
  set(ui deps/imgui)
  add_library(diva_ui STATIC ${ui}/imgui.cpp ${ui}/imgui_draw.cpp ${ui}/imgui_tables.cpp
    ${ui}/imgui_widgets.cpp ${ui}/backends/imgui_impl_sdl2.cpp deps/stb/stb_vorbis.c)
  target_include_directories(diva_ui PUBLIC ${ui} ${ui}/backends deps/stb)
  target_link_libraries(diva_ui PUBLIC SDL2::SDL2-static)

  # 图形、解码、输入和交互层。上传对象的生命周期受 Renderer 约束。
  add_library(diva_desktop STATIC)
  target_link_libraries(diva_desktop PUBLIC diva_core diva_ui bgfx bx vpx)
  include(cmake/Shaders.cmake)
  target_compile_definitions(diva_desktop PUBLIC SDL_MAIN_HANDLED)
  if(WIN32)
    target_link_libraries(diva_desktop PUBLIC psapi user32 shell32)
  endif()
  add_executable(AnyDIVA)
  # 独立编译实机检查入口，保留发行版 --check-* 命令和正式输入、渲染路径。
  target_sources(AnyDIVA PRIVATE
    tests/player/reload.cc tests/player/controls.cc tests/player/live.cc tests/player/menu_flow.cc tests/player/branch.cc)
  target_link_libraries(AnyDIVA PRIVATE diva_desktop)
  set_target_properties(AnyDIVA PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
  install(TARGETS AnyDIVA RUNTIME DESTINATION .)
  # 只分发示例，更新安装时不能覆盖现有配置和成绩。
  install(FILES preferences.example.json DESTINATION .)
  foreach(lib IN ITEMS bgfx bx bimg)
    install(FILES "deps/engine/${lib}/LICENSE" DESTINATION licenses RENAME "${lib}.txt")
  endforeach()
  install(FILES deps/sdl/LICENSE.txt DESTINATION licenses RENAME SDL2.txt)
  install(FILES deps/imgui/LICENSE.txt DESTINATION licenses RENAME imgui.txt)
  install(FILES deps/stb/LICENSE DESTINATION licenses RENAME stb.txt)
  install(FILES deps/xxhash/LICENSE DESTINATION licenses RENAME xxhash.txt)
  install(FILES deps/libdeflate/COPYING DESTINATION licenses RENAME libdeflate.txt)
  install(DIRECTORY licenses/ DESTINATION licenses)
  install(DIRECTORY deps/engine/bimg/3rdparty/ DESTINATION licenses/bimg
    FILES_MATCHING PATTERN "*LICENSE*")
  file(TO_CMAKE_PATH "${ZLIB_ROOT}" ZLIB_CMAKE_ROOT)
  if(EXISTS "${ZLIB_CMAKE_ROOT}/share/licenses/zlib/LICENSE")
    install(FILES "${ZLIB_CMAKE_ROOT}/share/licenses/zlib/LICENSE" DESTINATION licenses RENAME zlib.txt)
  endif()
endif()

add_subdirectory(src)

if(BUILD_TESTING)
  include(cmake/Tests.cmake)
endif()
