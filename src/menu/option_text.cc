#include "menu/option_text.h"

#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <utility>

#include "menu/menu_language.h"
#include "resources/asset_io.h"
#include "resources/rom.h"
#include "resources/utf8.h"

namespace anydiva {
namespace {

// 九份原始表均小于 50 KiB。独立限制文件和单项的扫描长度，防止损坏资源拖慢每帧查表。
constexpr std::size_t kMaxTable = 1024 * 1024;
constexpr std::size_t kMaxText = 4096;
constexpr std::size_t kOffsetSize = 4;

// str_array.bin 首项的绝对偏移同时界定小端索引区。多条记录可以共用同一字符串，
// 因此不能用下一条记录的偏移推算长度。调用方先验证索引范围。
std::uint32_t Offset(std::string_view table, std::size_t id) {
  const auto* p =
      reinterpret_cast<const unsigned char*>(table.data() + id * kOffsetSize);
  return p[0] | (p[1] << 8) | (p[2] << 16) | (std::uint32_t{p[3]} << 24);
}

}  // namespace

bool OptionText::Load(const std::filesystem::path& rom_root,
                      std::string_view code) {
  table_.clear();
  code = code.empty() ? "ja" : MenuLanguageCode(code);
  if (code.empty() || rom_root.empty())
    return false;
  if (code == "ja")
    code = "jp";

  try {
    Rom rom;
    rom.root = rom_root;
    const auto path =
        rom.Local("lang2/" + std::string(code) + "/str_array.bin");
    if (!AssetIsFile(path))
      return false;
    const auto size = AssetSize(path);
    if (size <= kOffsetSize || size > kMaxTable)
      return false;
    AssetInput file(path, std::ios::binary);
    std::string bytes(static_cast<std::size_t>(size), '\0');
    if (!file.read(bytes.data(), static_cast<std::streamsize>(size)))
      return false;
    const auto first = Offset(bytes, 0);
    if (first < kOffsetSize || first % kOffsetSize || first >= size)
      return false;
    table_ = std::move(bytes);
    return true;
  } catch (const std::runtime_error&) {
    // 语言表可缺省。ROM 路径检查和文件访问失败时仍能进入选项页。
    return false;
  }
}

std::string_view OptionText::Lookup(int id, std::string_view fallback) const {
  if (id < 0 || table_.size() < kOffsetSize)
    return fallback;
  const auto first = Offset(table_, 0);
  if (static_cast<std::size_t>(id) >= first / kOffsetSize)
    return fallback;
  const auto start = Offset(table_, id);
  if (start < first || start >= table_.size())
    return fallback;
  auto text = std::string_view(table_).substr(start, kMaxText + 1);
  const auto length = text.find('\0');
  if (length == 0 || length == std::string_view::npos)
    return fallback;
  text = text.substr(0, length);
  if (text == "BLANK")
    return fallback;
  auto remaining = text;
  while (!remaining.empty())
    if (unicode::NextCodepoint(remaining) > 0x10ffff)
      return fallback;
  return text;
}

}  // namespace anydiva
