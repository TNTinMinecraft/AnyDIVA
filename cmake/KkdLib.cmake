# 只构建锁定版本的 FARC 读取器。不要把上游的文件写入、路径枚举、
# Win32 头、SIMD 数学库或 MSVC 内存流引入资源层。原始 FetchContent 树保持只读。
set(kk "${kkdlib_SOURCE_DIR}")
set(reader "${kkdlib_BINARY_DIR}/reader")
file(MAKE_DIRECTORY "${reader}/prj")
foreach(header IN ITEMS farc.hpp prj/rijndael.hpp)
  configure_file("${kk}/${header}" "${reader}/${header}" COPYONLY)
endforeach()
file(CONFIGURE OUTPUT "${reader}/default.hpp" CONTENT [=[
#pragma once
#include <bit>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
]=] @ONLY)

# 上游把读写和目录操作写在同一个翻译单元。以完整声明为边界，升级依赖后
# 匹配失败必须停止配置，不能静默混入磁盘操作或输出半个函数。
function(kkd_section variable start end)
  string(FIND "${farc}" "${start}" first)
  string(FIND "${farc}" "${end}" last)
  if(first LESS 0 OR last LESS_EQUAL first)
    message(FATAL_ERROR "KKdLib reader layout changed at ${start}")
  endif()
  math(EXPR length "${last} - ${first}")
  string(SUBSTRING "${farc}" ${first} ${length} section)
  set(${variable} "${section}" PARENT_SCOPE)
endfunction()

function(kkd_replace variable before after)
  string(FIND "${${variable}}" "${before}" pos)
  string(FIND "${${variable}}" "${before}" last REVERSE)
  if(pos LESS 0 OR (NOT "${ARGV3}" STREQUAL "ALL" AND NOT pos EQUAL last))
    message(FATAL_ERROR "Unexpected KKdLib source at ${before}")
  endif()
  string(REPLACE "${before}" "${after}" result "${${variable}}")
  set(${variable} "${result}" PARENT_SCOPE)
endfunction()

set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
  "${kk}/farc.cpp" "${kk}/prj/rijndael.cpp")
file(READ "${kk}/farc.cpp" farc)
kkd_section(credit "/*" "#include \"farc.hpp\"")
kkd_section(constants "static const uint8_t key[]" "static errno_t farc_get_files")
kkd_section(ctor "farc::farc(" "farc_file* farc::add_file(")
kkd_section(directory "static errno_t farc_read_header(farc* f, stream& s) {"
  "static void farc_unpack_files(farc* f, stream& s, bool save) {")
kkd_section(member "static void farc_unpack_file(farc* f, stream& s, farc_file* ff, bool save,"
  "    if (!save)\n        return;")

# 限制目录内的字符串扫描，临时缓冲由作用域释放，包括短读和错误返回。
kkd_replace(directory "static errno_t" "static int")
kkd_replace(directory "dt = d_t = force_malloc<uint8_t>(header_length);"
  "s.check_directory(header_length, f->signature, f->ft);
    std::vector<uint8_t> buffer(header_length); dt = d_t = buffer.data();")
kkd_replace(directory "free_def(d_t);" "" ALL)
kkd_replace(directory "if (header_length < f->header_size"
  "if (header_length > buffer.size() - 16 || header_length < f->header_size")
kkd_replace(directory "dt += sizeof(uint32_t) * 3 + f->header_padding;"
  "if (f->header_padding > header_length - 12) return -6;
        dt += sizeof(uint32_t) * 3 + f->header_padding;")
kkd_replace(directory "f->files.reserve(files_count);\n        while"
  "CheckDirectory(dt, d_t + 16, header_length, f->entry_size, files_count);\n        f->files.reserve(files_count);\n        while")
kkd_replace(directory "size_t files_count = 0;"
  "CheckDirectory(dt, d_t, header_length, entry_size);\n    size_t files_count = 0;")
kkd_replace(member "void* temp = force_malloc(temp_s);"
  "std::vector<uint8_t> storage(temp_s); void* temp = storage.data();")
kkd_replace(member "free_def(temp);" "")
kkd_replace(member "ff->size_compressed = temp_s - t[temp_s - 1];"
  "if (t[temp_s - 1] > temp_s) throw std::runtime_error(\"Invalid FARC length\");
                ff->size_compressed = temp_s - t[temp_s - 1];")
file(CONFIGURE OUTPUT "${reader}/farc_reader.inc"
  CONTENT "${credit}${constants}${ctor}${directory}${member}\n}\n" @ONLY)

# 非 x86 和通用回归构建直接用上游已有的标量路径。仅单独的指令实现需要 -maes。
file(READ "${kk}/prj/rijndael.cpp" rij)
kkd_replace(rij "_rotl(" "std::rotl(" ALL)
kkd_replace(rij "_rotr(" "std::rotr(" ALL)
option(ANYDIVA_KKD_SCALAR "Use the portable KKdLib implementation even on x86" OFF)
if(NOT ANYDIVA_KKD_SCALAR AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64)$"
   AND NOT APPLE AND NOT ANDROID AND CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
  set_source_files_properties("${reader}/prj/rijndael.cpp" PROPERTIES COMPILE_OPTIONS -maes)
  set_source_files_properties(src/resources/kkd_reader.cc PROPERTIES COMPILE_DEFINITIONS ANYDIVA_KKD_AES_NI)
else()
  kkd_replace(rij "#include <wmmintrin.h>" "")
  kkd_replace(rij "if (cpu_caps_aes_ni) {" "#if 0\n    if (cpu_caps_aes_ni) {" ALL)
  kkd_replace(rij "    prj_rijndael_detail::StateUnion state;" "#endif\n    prj_rijndael_detail::StateUnion state;" ALL)
endif()
file(CONFIGURE OUTPUT "${reader}/prj/rijndael.cpp" CONTENT "${rij}" @ONLY)
target_sources(diva_archive PRIVATE "${reader}/prj/rijndael.cpp")
target_include_directories(diva_archive PRIVATE "${reader}")
if(NOT MSVC)
  set_source_files_properties(src/resources/kkd_reader.cc src/resources/archive.cc
    PROPERTIES COMPILE_OPTIONS "-Wno-multichar;-fno-strict-aliasing")
endif()
