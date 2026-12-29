#include <array>
#include <bit>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <system_error>

#include "resources/a3da.h"

namespace anydiva::a3da {
namespace {

// 目录用大端，BL 曲线用小端。读数前用减法校验，兼容非对齐成员。
std::uint32_t Word(Text data, std::size_t pos, bool big = false) {
  if (pos > data.size() || data.size() - pos < 4)
    throw std::invalid_argument("Truncated A3DC field");
  std::uint32_t value = 0;
  for (int i = 0; i < 4; ++i)
    value = (value << 8) |
            static_cast<unsigned char>(data[pos + (big ? i : 3 - i)]);
  return value;
}

// 两个段均按成员起点定位，曲线内部的偏移则相对于 BL 段。
Text Section(Text data, std::size_t entry, std::size_t directory_end) {
  const auto start = Word(data, entry + 4, true);
  const auto length = Word(data, entry + 8, true);
  if (start < directory_end || start > data.size() ||
      length > data.size() - start)
    throw std::invalid_argument("Invalid A3DC section");
  return data.substr(start, length);
}

// 用可回读为相同 binary32 的最短表示复用 Curve 和光照、层级等属性读取器。
void AppendFloat(std::string& result, std::uint32_t bits) {
  const float x = std::bit_cast<float>(bits);
  if (!std::isfinite(x))
    throw std::invalid_argument("Non-finite A3DC key");
  char text[32];
  const auto end = std::to_chars(text, text + sizeof text, x);
  if (end.ec != std::errc{})
    throw std::invalid_argument("Invalid A3DC number");
  result.append(text, end.ptr);
}

// 对同一偏移的重复引用也计入预算，避免小文件反复展开同一组长曲线。
class ClipProperties {
 public:
  explicit ClipProperties(Text binary) : binary_(binary) {}

  // 只有明确标为 bin_offset 的行才解析二进制，其他属性保留原值与顺序。
  void Add(Text key, Text value) {
    constexpr Text suffix = ".bin_offset";
    if (!key.ends_with(suffix)) {
      result_.append(key).append("=").append(value).append("\n");
      return;
    }
    key.remove_suffix(suffix.size());
    std::uint32_t offset{};
    const auto end =
        std::from_chars(value.data(), value.data() + value.size(), offset);
    if (end.ec != std::errc{} || end.ptr != value.data() + value.size() ||
        key.size() > 1024 || offset >= binary_.size())
      throw std::invalid_argument("Invalid A3DC offset");
    constexpr Text transform = "model_transform";
    if (!key.ends_with(transform)) {
      AppendCurve(key, offset);
      return;
    }
    key.remove_suffix(transform.size());
    // 一个变换表有十个曲线偏移，末尾两个保留字不参与求值。
    constexpr std::array<Text, 10> channels{
        "scale.x", "scale.y", "scale.z", "rot.x",   "rot.y",
        "rot.z",   "trans.x", "trans.y", "trans.z", "visibility"};
    for (std::size_t i = 0; i < channels.size(); ++i)
      AppendCurve(std::string(key).append(channels[i]),
                  Word(binary_, offset + i * 4));
  }

  std::string Finish() { return std::move(result_); }

 private:
  // 常量占 8 字节。动画头另有结束帧、键数，每个键按帧、值、入切线、出切线排列。
  void AppendCurve(Text name, std::size_t offset) {
    const auto flags = Word(binary_, offset);
    const unsigned type = flags & 255;
    const auto pre = (flags >> 8) & 15, post = (flags >> 12) & 15;
    if (type > 4 || pre > 4 || post > 4 || flags >> 16 ||
        result_.size() > kLimit)
      throw std::invalid_argument("Invalid A3DC curve");
    const auto constant = Word(binary_, offset + 4);
    auto field = [&](Text label) -> std::string& {
      return result_.append(name).append(label).append("=");
    };
    field(".type") += std::to_string(type) + "\n";
    if (type == 0)
      return;
    if (type == 1) {
      AppendFloat(field(".value"), constant);
      result_ += '\n';
      return;
    }
    const auto count = Word(binary_, offset + 12);
    offset += 16;
    if (!count || count > 500000 || count > (binary_.size() - offset) / 16)
      throw std::invalid_argument("Invalid A3DC key count");
    if (pre)
      field(".ep_type_pre") += std::to_string(pre) + "\n";
    if (post)
      field(".ep_type_post") += std::to_string(post) + "\n";
    field(".raw_data_key_type") += "3\n";
    field(".raw_data.value_list_size") += std::to_string(count * 4) + "\n";
    field(".raw_data.value_list");
    for (unsigned i = 0; i < count * 4; ++i) {
      if (result_.size() > kLimit)
        throw std::invalid_argument("A3DC expansion limit");
      if (i)
        result_ += ',';
      AppendFloat(result_, Word(binary_, offset + 4 * i));
    }
    result_ += '\n';
  }

  static constexpr std::size_t kLimit = 96u * 1024 * 1024;
  Text binary_;
  std::string result_ = "#A3DA__________\n";
};

}  // namespace

std::string ReadBinaryClip(Text bytes) {
  if (bytes.size() < 64 || !bytes.starts_with("#A3DC") ||
      Word(bytes, 28, true) != 0x00020010)
    return {};
  try {
    const std::size_t directory = Word(bytes, 24, true);
    if (directory < 32 || directory > bytes.size() - 32)
      return {};
    Text properties, binary;
    for (auto p : {directory, directory + 16}) {
      const auto part = Section(bytes, p, directory + 32);
      if (Word(bytes, p, true) == 0x50000000)
        properties = part;
      else if (Word(bytes, p, true) == 0x424c0000)
        binary = part;
    }
    if (properties.empty() || binary.empty() ||
        (properties.data() < binary.data() + binary.size() &&
         binary.data() < properties.data() + properties.size()))
      return {};
    ClipProperties result(binary);
    Lines(properties, [&](Text key, Text value) { result.Add(key, value); });
    return result.Finish();
  } catch (const std::invalid_argument&) {
    return {};
  }
}

}  // namespace anydiva::a3da
