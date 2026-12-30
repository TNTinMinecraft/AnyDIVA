#ifndef ANYDIVA_SRC_PLATFORM_SHA256_H_
#define ANYDIVA_SRC_PLATFORM_SHA256_H_

#include <cstddef>
#include <memory>
#include <string>
#include <string_view>

namespace anydiva {

/// 每个输入独占上下文。审计表统一记录 64 个小写十六进制字符。
class Sha256 {
 public:
  Sha256();
  ~Sha256();
  Sha256(const Sha256&) = delete;
  Sha256& operator=(const Sha256&) = delete;

  static std::string Digest(std::string_view bytes);
  void Append(const char* data, std::size_t bytes);
  /// 结束本次输入，之后不再追加数据。
  std::string Finish();

 private:
  struct Context;
  std::unique_ptr<Context> context_;
};

}  // namespace anydiva

#endif  // ANYDIVA_SRC_PLATFORM_SHA256_H_
