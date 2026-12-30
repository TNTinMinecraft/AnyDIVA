# 默认读取已随源码提供的头文件。指定 shaderc 时输出到当前构建目录，允许多个后端构建并发进行。
if(ANYDIVA_SHADERC)
  if(NOT EXISTS "${ANYDIVA_SHADERC}")
    message(FATAL_ERROR "ANYDIVA_SHADERC not found: ${ANYDIVA_SHADERC}")
  endif()
  find_package(Python3 REQUIRED COMPONENTS Interpreter)
  set(shader_dir "${CMAKE_CURRENT_BINARY_DIR}/shaders")
  set(shader_header "${shader_dir}/material.bin.h")
  file(GLOB shader_sources CONFIGURE_DEPENDS "shaders/*.sc" "shaders/*.sh")
  add_custom_command(OUTPUT "${shader_header}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${shader_dir}"
    COMMAND Python3::Interpreter -B "${CMAKE_CURRENT_SOURCE_DIR}/shaders/compile.py"
            "${ANYDIVA_SHADERC}" "${BGFX_DIR}/src" --output "${shader_header}"
    DEPENDS ${shader_sources} shaders/compile.py "${ANYDIVA_SHADERC}"
            "${BGFX_DIR}/src/bgfx_shader.sh" "${BGFX_DIR}/src/bgfx_compute.sh"
    COMMENT "Compiling and checking embedded bgfx programs"
    VERBATIM)
  add_custom_target(anydiva_shaders DEPENDS "${shader_header}")
  add_dependencies(diva_desktop anydiva_shaders)
  target_include_directories(diva_desktop PRIVATE "${shader_dir}")
else()
  target_include_directories(diva_desktop PRIVATE shaders)
endif()
