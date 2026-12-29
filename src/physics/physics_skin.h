#ifndef ANYDIVA_SRC_PHYSICS_PHYSICS_SKIN_H_
#define ANYDIVA_SRC_PHYSICS_PHYSICS_SKIN_H_

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "animation/rig_math.h"
#include "physics/physics.h"

namespace anydiva::rig::physics_detail {

/// 从原始对象集的 _obj.bin 读取骨骼、扩展块和布料映射。只借用归档成员的字节，
/// 读取期间调用方必须保持源缓冲区有效。返回的字符串、矩阵及映射均按值保存。
/// 皮肤表和名称表的偏移相对于文件起点，网格内部的偏移相对于所属对象起点。
class SkinReader {
  std::span<const std::uint8_t> data_;
  std::size_t strings_{}, string_count_{};

 public:
  /// 对象、蒙皮及扩展表在文件中的绝对偏移。后两者允许为零，表示对应表缺失。
  std::size_t object{}, skin{}, extra{};

  /// 按对象序号定位蒙皮和扩展字符串表，拒绝未知签名、越界序号及截断的指针表。
  explicit SkinReader(const SkinSource& src) : data_(src.data) {
    auto magic = U32(0);
    Require(magic == 0x05062500 || magic == 0x05062501,
            "Invalid object signature");
    auto count = U32(4);
    Require(count <= 65536 && src.index < count, "Invalid object index");
    object = U32(U32(12) + 4 * src.index);
    if (auto skins = U32(16))
      skin = U32(skins + 4 * src.index);
    if (skin && (extra = U32(skin + 12)) != 0) {
      string_count_ = U32(extra + 24);
      strings_ = U32(extra + 28);
      Check(strings_, string_count_, 4);
    }
  }

  /// 结构校验失败时中止当前对象的解析，由上层资源加载流程报告错误。
  static void Require(bool value, const char* message) {
    if (!value)
      throw std::runtime_error(message);
  }

  /// 验证从 offset 开始的 count 条记录均完整。stride 为正字节数，用除法避免乘积溢出。
  void Check(std::size_t offset, std::size_t count,
             std::size_t stride = 1) const {
    Require(offset <= data_.size() && count <= (data_.size() - offset) / stride,
            "Truncated object skin");
  }

  /// 按小端序读取 32 位值，支持未对齐的归档字段。
  std::uint32_t U32(std::size_t at) const {
    Check(at, 4);
    const auto* p = data_.data() + at;
    return p[0] | (p[1] << 8) | (p[2] << 16) | (std::uint32_t(p[3]) << 24);
  }

  /// 按小端序读取 16 位的骨表、网格或布料点索引。
  unsigned U16(std::size_t at) const {
    Check(at, 2);
    return data_[at] | (data_[at + 1] << 8);
  }

  /// 按原始位模式读取单精度数，阻止 NaN 或无穷大进入姿态和物理解算。
  float Number(std::size_t at) const {
    float v = std::bit_cast<float>(U32(at));
    Require(std::isfinite(v), "Non-finite skin parameter");
    return v;
  }

  /// 按 X、Y、Z 顺序读取三分量，保留资源原有的局部坐标和单位。
  Vec ReadVector(std::size_t at) const {
    return {Number(at), Number(at + 4), Number(at + 8)};
  }

  /// 把文件中的行优先 4×4 矩阵重排为渲染器的列优先存储，不改变矩阵的数学含义。
  Mat Matrix(std::size_t at) const {
    Mat m;
    for (int col = 0; col < 4; ++col)
      for (int row = 0; row < 4; ++row)
        m[col * 4 + row] = Number(at + 4 * (row * 4 + col));
    return m;
  }

  /// 从字节位置 at 读取有界的零结尾名称，统一 ASCII 大小写供骨名和对象名匹配。
  /// 零偏移表示未命名。超过字段宽度或文件末尾仍未终止的字符串视为损坏。
  std::string Text(std::size_t at, std::size_t limit = 4096) const {
    if (!at)
      return {};
    Check(at, 1);
    auto* p = reinterpret_cast<const char*>(data_.data() + at);
    auto* end = static_cast<const char*>(
        std::memchr(p, 0, std::min(limit, data_.size() - at)));
    Require(end, "Unterminated object name");
    std::string value(p, end);
    for (char& c : value)
      if (c >= 'A' && c <= 'Z')
        c += 'a' - 'A';
    return value;
  }

  /// 读取存放在 at 的文件偏移，再读取该偏移指向的名称。
  std::string Name(std::size_t at) const { return Text(U32(at)); }

  /// 扩展骨编号用 0x8000 标识，低 15 位索引当前对象的字符串表。
  /// 普通骨编号由角色骨库处理，此处返回空串。
  std::string Symbol(std::size_t at) const {
    auto id = U32(at);
    if (!(id & 0x8000))
      return {};
    std::size_t index = id & 0x7fff;
    Require(index < string_count_, "Invalid extended bone index");
    return Name(strings_ + 4 * index);
  }

  /// 在 216 字节定长网格记录中匹配小写名称，返回记录的文件绝对偏移，未找到时返回零。
  std::size_t Mesh(std::string_view uid) const {
    auto count = U32(object + 24);
    std::size_t offset = object + U32(object + 28);
    Require(count <= 65536, "Invalid mesh count");
    Check(offset, count, 216);
    for (unsigned i = 0; i < count; ++i, offset += 216)
      if (Text(offset + 152, 64) == uid)
        return offset;
    return 0;
  }

  /// 读出原始网格顶点到 CLS 物理点的映射。同一点可以被多个接缝顶点引用。
  /// 先校验原始顶点数，再校验每个物理点索引，调用方之后才能压缩子网格的顶点。
  std::vector<int> Mapping(std::size_t at, std::size_t mesh_offset,
                           std::size_t grid_size) const {
    unsigned n = U16(at);
    Require(n > 0 && n == U32(mesh_offset + 36), "Invalid cloth mesh mapping");
    Check(at + 2, n, 2);
    std::vector<int> indices(n);
    for (unsigned i = 0; i < n; ++i) {
      auto index = U16(at + 2 + 2 * i);
      Require(index < grid_size, "Invalid cloth point index");
      indices[i] = int(index);
    }
    return indices;
  }
};
}  // namespace anydiva::rig::physics_detail

#endif  // ANYDIVA_SRC_PHYSICS_PHYSICS_SKIN_H_
