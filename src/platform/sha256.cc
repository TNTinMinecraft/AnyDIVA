#include "platform/sha256.h"

#include <array>
#include <stdexcept>

#include <mbedtls/sha256.h>

namespace anydiva {

struct Sha256::Context {
  mbedtls_sha256_context state;

  Context() { mbedtls_sha256_init(&state); }
  ~Context() { mbedtls_sha256_free(&state); }
};

Sha256::Sha256() : context_(std::make_unique<Context>()) {
  if (mbedtls_sha256_starts(&context_->state, 0) != 0)
    throw std::runtime_error("Cannot start SHA-256");
}

Sha256::~Sha256() = default;

std::string Sha256::Digest(std::string_view bytes) {
  Sha256 sha;
  sha.Append(bytes.data(), bytes.size());
  return sha.Finish();
}

void Sha256::Append(const char* data, std::size_t bytes) {
  const auto* input = reinterpret_cast<const unsigned char*>(data);
  if (mbedtls_sha256_update(&context_->state, input, bytes) != 0)
    throw std::runtime_error("Cannot update SHA-256");
}

std::string Sha256::Finish() {
  std::array<unsigned char, 32> digest{};
  if (mbedtls_sha256_finish(&context_->state, digest.data()) != 0)
    throw std::runtime_error("Cannot finish SHA-256");
  constexpr char kHex[] = "0123456789abcdef";
  std::string text;
  text.reserve(digest.size() * 2);
  for (unsigned b : digest) {
    text += kHex[b >> 4];
    text += kHex[b & 15];
  }
  return text;
}

}  // namespace anydiva
