#ifndef ANYDIVA_DEPS_CPK_MBEDTLS_CONFIG_H_
#define ANYDIVA_DEPS_CPK_MBEDTLS_CONFIG_H_

// 上游在 Linux（含 Android）上探测 ARM 指令，其他平台只在目标明确支持时启用。
#define MBEDTLS_HAVE_ASM
#define MBEDTLS_PLATFORM_C
#define MBEDTLS_AES_C
#define MBEDTLS_AESNI_C
#if defined(__linux__) || defined(__ARM_FEATURE_AES) || defined(__ARM_FEATURE_CRYPTO)
#define MBEDTLS_AESCE_C
#endif
#define MBEDTLS_CIPHER_C
#define MBEDTLS_CIPHER_MODE_CBC
#define MBEDTLS_CIPHER_PADDING_PKCS7

// DSC 审计和 CPK 校验共用摘要实现。
#define MBEDTLS_SHA256_C

#endif  // ANYDIVA_DEPS_CPK_MBEDTLS_CONFIG_H_
