# 使用同一份配置编译库和调用方，避免结构布局或可用接口不一致。
# 只引入已有包格式和校验工具需要的组件，不构建 TLS、网络及证书工具。
FetchContent_MakeAvailable(mbedtls)
add_library(diva_cpk_config INTERFACE)
target_include_directories(diva_cpk_config INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/deps")
target_include_directories(diva_cpk_config SYSTEM INTERFACE "${mbedtls_SOURCE_DIR}/include")
target_compile_definitions(diva_cpk_config INTERFACE MBEDTLS_CONFIG_FILE="cpk/mbedtls_config.h")

# 对象直接归入 libdiva_archive，独立链接的本地探针也能沿用原有静态库。
add_library(diva_cpk_crypto OBJECT)
foreach(unit IN ITEMS aes aesni aesce cipher cipher_wrap constant_time platform platform_util sha256)
  target_sources(diva_cpk_crypto PRIVATE "${mbedtls_SOURCE_DIR}/library/${unit}.c")
endforeach()
target_link_libraries(diva_cpk_crypto PUBLIC diva_cpk_config)
target_link_libraries(diva_archive PRIVATE diva_cpk_crypto)
