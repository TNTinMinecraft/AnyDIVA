# 只编译并链接探针，不在宿主机运行交叉编译的程序。
include(CheckCXXSourceCompiles)
include(CMakePushCheckState)
add_library(diva_standard INTERFACE)
target_link_libraries(diva_standard INTERFACE Threads::Threads)
cmake_push_check_state(RESET)
check_cxx_source_compiles([=[
  #include <charconv>
  int main() {
    const char s[] = "1.5";
    float f;
    double d;
    return std::from_chars(s, s + 3, f).ptr != std::from_chars(s, s + 3, d).ptr;
  }
]=] ANYDIVA_HAS_FLOAT_FROM_CHARS)
if(NOT ANYDIVA_HAS_FLOAT_FROM_CHARS)
  FetchContent_MakeAvailable(fast_float)
  target_include_directories(diva_standard SYSTEM INTERFACE "${fast_float_SOURCE_DIR}/include")
  target_compile_definitions(diva_standard INTERFACE ANYDIVA_USE_FAST_FLOAT)
endif()

set(CMAKE_REQUIRED_LIBRARIES Threads::Threads)
set(jthread_probe [=[
  #include <thread>
  #include <stop_token>
  int main() {
    std::jthread worker([](std::stop_token) {});
    worker.request_stop();
  }
]=])
check_cxx_source_compiles("${jthread_probe}" ANYDIVA_HAS_JTHREAD)
if(NOT ANYDIVA_HAS_JTHREAD)
  # 部分 libc++ 版本仍需单独打开 jthread 和 stop_token。
  set(CMAKE_REQUIRED_FLAGS "-fexperimental-library")
  check_cxx_source_compiles("${jthread_probe}" ANYDIVA_HAS_EXPERIMENTAL_JTHREAD)
  if(NOT ANYDIVA_HAS_EXPERIMENTAL_JTHREAD)
    message(FATAL_ERROR "AnyDIVA needs C++20 std::jthread and std::stop_token")
  endif()
  target_compile_options(diva_standard INTERFACE $<$<COMPILE_LANGUAGE:CXX>:-fexperimental-library>)
  target_link_options(diva_standard INTERFACE -fexperimental-library)
endif()
cmake_pop_check_state()
