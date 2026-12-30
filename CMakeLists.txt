cmake_minimum_required(VERSION 3.24)
project(AnyDIVA VERSION 0.1.0 LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(ANDROID)
  # NDK 默认只生成可链接进应用的核心。交叉编译预设会显式启用设备测试。
  set(CMAKE_POSITION_INDEPENDENT_CODE ON)
  option(ANYDIVA_ANDROID_CATALOG "Build the Android SDL2 player" OFF)
  option(BUILD_TESTING "Build device test executables" OFF)
  option(ANYDIVA_DESKTOP "Build the SDL2 + bgfx desktop player" OFF)
endif()
include(CTest)
if(MSVC)
  add_compile_options(/utf-8)
elseif(MINGW)
  add_link_options(-static -static-libgcc -static-libstdc++)
endif()

option(ANYDIVA_DESKTOP "Build the SDL2 + bgfx desktop player" ON)
option(ANYDIVA_DESKTOP_PROBE_ONLY "Build only the SDL2/bgfx startup probe" OFF)
include(cmake/Dependencies.cmake)
if(ANYDIVA_DESKTOP_PROBE_ONLY)
  include(cmake/DesktopGraphics.cmake)
  return()
endif()

set(ANYDIVA_SHADERC "" CACHE FILEPATH "Optional bgfx shaderc to regenerate embedded shaders in the build tree")
option(ANYDIVA_ROM_TESTS "Run integration tests against an extracted ROM" OFF)
option(ANYDIVA_REFERENCE_TESTS "Also compare local, offline motion, gameplay and physics fixtures" OFF)
set(ANYDIVA_REFERENCES "${CMAKE_CURRENT_SOURCE_DIR}/../divamegamix" CACHE PATH "Offline reference tables")
set(ANYDIVA_OPD_CSV "${CMAKE_CURRENT_SOURCE_DIR}/../SteamRomLoader/win-x64/audit-physics.csv" CACHE FILEPATH "Offline OPD audit")
set(ANYDIVA_ROM "${CMAKE_CURRENT_SOURCE_DIR}/../Steam_DLC/rom" CACHE PATH "Integration test input")

if(WIN32)
  set(ZLIB_USE_STATIC_LIBS ON)
endif()
find_package(ZLIB REQUIRED)
find_package(Threads REQUIRED)
include(cmake/StandardLibrary.cmake)
FetchContent_MakeAvailable(kkdlib libdeflate)
set(LIBDEFLATE_BUILD_SHARED_LIB OFF CACHE BOOL "" FORCE)
set(LIBDEFLATE_BUILD_GZIP OFF CACHE BOOL "" FORCE)
add_subdirectory("${libdeflate_SOURCE_DIR}" "${libdeflate_BINARY_DIR}" EXCLUDE_FROM_ALL)
# 原始 CPK 与 FARC 共用只读归档层。
add_library(diva_archive STATIC src/resources/archive.cc
  src/resources/asset_io.cc src/resources/camera_settings.cc
  src/resources/cpk_reader.cc src/resources/mod_plan.cc
  src/resources/cpk_index.cc src/resources/cp932.cc
  deps/cpk/mml_cpk.cc src/resources/kkd_reader.cc)
target_include_directories(diva_archive PRIVATE src deps)
include(cmake/KkdLib.cmake)
include(cmake/CpkCrypto.cmake)
target_link_libraries(diva_archive PRIVATE libdeflate_static ZLIB::ZLIB diva_standard)
set_source_files_properties(src/app/arguments.cc PROPERTIES COMPILE_DEFINITIONS "ANYDIVA_VERSION=\"${PROJECT_VERSION}\"")
# 资源与模拟层不依赖 SDL、ImGui 或显卡，在 CPU 参考测试中单独链接。
add_library(diva_core STATIC)
target_include_directories(diva_core PUBLIC src)
target_compile_definitions(diva_core PRIVATE ANYDIVA_HAS_ZLIB=1)
target_link_libraries(diva_core PUBLIC ZLIB::ZLIB diva_archive diva_standard)
if(WIN32)
  target_link_libraries(diva_core PRIVATE shell32 psapi)
  target_compile_definitions(diva_core PUBLIC NOMINMAX WIN32_LEAN_AND_MEAN)
endif()
if(ANYDIVA_DESKTOP OR (ANDROID AND ANYDIVA_ANDROID_CATALOG))
  include(cmake/DesktopGraphics.cmake)
  FetchContent_MakeAvailable(imgui)
  set(ui "${imgui_SOURCE_DIR}")
  add_library(diva_ui STATIC ${ui}/imgui.cpp ${ui}/imgui_draw.cpp ${ui}/imgui_tables.cpp
    ${ui}/imgui_widgets.cpp ${ui}/backends/imgui_impl_sdl2.cpp)
  target_include_directories(diva_ui PUBLIC ${ui} ${ui}/backends)
  target_link_libraries(diva_ui PUBLIC SDL2::SDL2-static)
  FetchContent_MakeAvailable(stb)
  target_sources(diva_ui PRIVATE "${stb_SOURCE_DIR}/stb_vorbis.c")
  target_include_directories(diva_ui PUBLIC "${stb_SOURCE_DIR}")
  # 两个宿主共用同一份图形、菜单、音频和播放器源码。
  add_library(diva_desktop STATIC)
  target_link_libraries(diva_desktop PUBLIC diva_core diva_ui diva_window bx)
  include(cmake/Shaders.cmake)
  if(ANDROID)
    target_compile_definitions(diva_desktop PRIVATE ANYDIVA_NO_VPX=1)
  endif()
endif()

if(ANYDIVA_DESKTOP)
  include(cmake/Vpx.cmake)
  target_link_libraries(diva_desktop PUBLIC vpx)
  if(TARGET desktop_probe)
    target_link_libraries(desktop_probe PRIVATE diva_ui diva_standard)
    target_compile_definitions(desktop_probe PRIVATE ANYDIVA_PROBE_IMGUI)
  endif()

  include(cmake/MetalPresent.cmake)
  add_executable(AnyDIVA)
  # 独立编译实机检查入口，保留发行版 --check-* 命令和正式输入、渲染路径。
  target_sources(AnyDIVA PRIVATE
    tests/player/reload.cc tests/player/controls.cc tests/player/live.cc tests/player/menu_flow.cc
    tests/player/fullscreen_menu.cc tests/player/branch.cc)
  target_link_libraries(AnyDIVA PRIVATE diva_desktop)
  set_target_properties(AnyDIVA PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
  if(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
    set_target_properties(AnyDIVA PROPERTIES
      MACOSX_BUNDLE TRUE
      MACOSX_BUNDLE_BUNDLE_NAME AnyDIVA
      MACOSX_BUNDLE_GUI_IDENTIFIER "io.github.TNTinMinecraft.AnyDIVA"
      MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}"
      MACOSX_BUNDLE_BUNDLE_VERSION "${PROJECT_VERSION}"
      MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/cmake/Info.plist.in")
    # Ninja 下链接器只签名 Mach-O，需将 Info.plist 一并纳入本机临时签名。
    if(NOT CMAKE_GENERATOR STREQUAL "Xcode")
      find_program(ANYDIVA_CODESIGN codesign REQUIRED)
      set_property(TARGET AnyDIVA APPEND PROPERTY LINK_DEPENDS
        "$<TARGET_BUNDLE_CONTENT_DIR:AnyDIVA>/Info.plist")
      add_custom_command(TARGET AnyDIVA POST_BUILD
        COMMAND "${ANYDIVA_CODESIGN}" --force --sign - --timestamp=none "$<TARGET_BUNDLE_DIR:AnyDIVA>"
        VERBATIM)
    endif()
  endif()
  install(TARGETS AnyDIVA RUNTIME DESTINATION . BUNDLE DESTINATION .)
  # 只分发示例，更新安装时不能覆盖现有配置和成绩。
  install(FILES preferences.example.json DESTINATION .)
  foreach(lib IN ITEMS bgfx bx bimg)
    install(FILES "${${lib}_SOURCE_DIR}/LICENSE" DESTINATION licenses RENAME "${lib}.txt")
  endforeach()
  install(FILES "${sdl_SOURCE_DIR}/LICENSE.txt" DESTINATION licenses RENAME SDL2.txt)
  install(FILES "${imgui_SOURCE_DIR}/LICENSE.txt" DESTINATION licenses RENAME imgui.txt)
  install(FILES "${stb_SOURCE_DIR}/LICENSE" DESTINATION licenses RENAME stb.txt)
  install(FILES "${libdeflate_SOURCE_DIR}/COPYING" DESTINATION licenses RENAME libdeflate.txt)
  install(FILES "${mbedtls_SOURCE_DIR}/LICENSE" DESTINATION licenses RENAME mbedtls.txt)
  if(NOT ANYDIVA_HAS_FLOAT_FROM_CHARS)
    install(FILES "${fast_float_SOURCE_DIR}/LICENSE-MIT" DESTINATION licenses RENAME fast_float.txt)
  endif()
  install(DIRECTORY licenses/ DESTINATION licenses)
  install(DIRECTORY "${bimg_SOURCE_DIR}/3rdparty/" DESTINATION licenses/bimg
    FILES_MATCHING PATTERN "*LICENSE*")
  file(TO_CMAKE_PATH "${ZLIB_ROOT}" ZLIB_CMAKE_ROOT)
  if(EXISTS "${ZLIB_CMAKE_ROOT}/share/licenses/zlib/LICENSE")
    install(FILES "${ZLIB_CMAKE_ROOT}/share/licenses/zlib/LICENSE" DESTINATION licenses RENAME zlib.txt)
  endif()
endif()

if(ANDROID AND ANYDIVA_ANDROID_CATALOG)
  # 与固定版本的 SDL 一起编译，确保私有窗口结构使用完全相同的配置。
  set(surface_bridge "${CMAKE_CURRENT_SOURCE_DIR}/android/app/src/main/cpp/sdl_surface.c")
  target_sources(SDL2-static PRIVATE "${surface_bridge}")
  set_source_files_properties("${surface_bridge}" TARGET_DIRECTORY SDL2-static
    PROPERTIES INCLUDE_DIRECTORIES "${sdl_SOURCE_DIR}/src")
  add_library(anydiva_catalog SHARED android/app/src/main/cpp/catalog.cc
    android/app/src/main/cpp/main.cc)
  target_link_libraries(anydiva_catalog PRIVATE diva_desktop android log EGL GLESv3)
  # SDLActivity 从应用库查找 SDL_main，SDL 自己在 JNI_OnLoad 注册所有 Java 方法。
  target_link_options(anydiva_catalog PRIVATE "-Wl,-u,JNI_OnLoad" "-Wl,-u,Java_org_libsdl_app_HIDDeviceManager_HIDDeviceRegisterCallback"
    "-Wl,--version-script=${CMAKE_CURRENT_SOURCE_DIR}/android/app/src/main/cpp/exports.map")
  set_property(TARGET anydiva_catalog APPEND PROPERTY LINK_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/android/app/src/main/cpp/exports.map")
endif()

add_subdirectory(src)

if(BUILD_TESTING)
  include(cmake/Tests.cmake)
  if(WIN32 OR CMAKE_SYSTEM_NAME STREQUAL "Darwin")
    # macOS 的 /var 可能是链接，Windows 沙箱可能重定向系统临时目录。
    # 将测试夹具放在可规范化的真实目录内，不放宽资源和写入路径检查。
    file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/test-tmp")
    file(REAL_PATH "${CMAKE_BINARY_DIR}/test-tmp" test_tmp)
    get_property(project_tests DIRECTORY PROPERTY TESTS)
    if(WIN32)
      set_property(TEST ${project_tests} APPEND PROPERTY ENVIRONMENT
                   "TMP=${test_tmp}" "TEMP=${test_tmp}")
    else()
      set_property(TEST ${project_tests} APPEND PROPERTY ENVIRONMENT "TMPDIR=${test_tmp}")
    endif()
  endif()
endif()
