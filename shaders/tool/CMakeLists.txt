cmake_minimum_required(VERSION 3.24)
project(AnyDIVAShaderTool LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Use the checked-out bgfx sources, including the original third-party licenses.
# This standalone target omits the WebGPU and DXIL dependencies.
get_filename_component(ENGINE "${CMAKE_CURRENT_LIST_DIR}/../../deps/engine" ABSOLUTE)
set(BGFX_DIR "${ENGINE}/bgfx")
set(BX_DIR "${ENGINE}/bx")
if(MINGW)
    add_compile_options(-Wa,-mbig-obj)
elseif(MSVC)
    add_compile_options(/bigobj /utf-8)
endif()

include("${ENGINE}/cmake/bx/bx.cmake")
include("${ENGINE}/cmake/bgfx/3rdparty/glslang.cmake")
include("${ENGINE}/cmake/bgfx/3rdparty/spirv-cross.cmake")
include("${ENGINE}/cmake/bgfx/3rdparty/spirv-opt.cmake")
target_precompile_headers(spirv-opt PRIVATE "${SPIRV_TOOLS}/source/opt/ir_context.h")

file(GLOB SHADERC_SOURCES CONFIGURE_DEPENDS "${BGFX_DIR}/tools/shaderc/*.cpp")
add_executable(shaderc ${SHADERC_SOURCES}
    "${BGFX_DIR}/src/shader.cpp"
    "${BGFX_DIR}/src/vertexlayout.cpp")
target_include_directories(shaderc PRIVATE "${ENGINE}/bimg/include" "${BGFX_DIR}/include")
target_compile_definitions(shaderc PRIVATE SHADERC_CONFIG_HAS_TINT=0 SHADERC_CONFIG_HAS_DXC=0)
target_link_libraries(shaderc PRIVATE bx glslang spirv-cross spirv-opt)
# The D3D11 optimizer visits the expanded FT material tree recursively.
if(MINGW)
    target_link_options(shaderc PRIVATE -Wl,--stack,16777216)
elseif(MSVC)
    target_link_options(shaderc PRIVATE /STACK:16777216)
endif()
