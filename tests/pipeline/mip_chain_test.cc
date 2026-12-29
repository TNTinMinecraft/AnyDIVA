#include "pipeline/mip_chain.h"

#include <algorithm>
#include <array>
#include <iostream>
#include <stdexcept>

#include "resources/texture_mips.h"
#include "scene/scene.h"

using namespace anydiva;

namespace {
/// 让 Release 构建也保留校验，失败时报告具体布局。
void Require(bool condition, const char* issue) {
  if (!condition)
    throw std::runtime_error(issue);
}

/// 构造 RGBA 四通道不同的灰阶图案，便于识别混面、通道串写和边界取样错误。
SceneImage Pattern(int width, int height, bool cube = false) {
  SceneImage image;
  image.width = width;
  image.height = height;
  image.cube = cube;
  for (int face = 0; face < (cube ? 6 : 1); ++face)
    for (int i = 0; i < width * height; ++i)
      for (int c = 0; c < 4; ++c)
        image.rgba.push_back(static_cast<uint8_t>(32 * face + 4 * i + c));
  return image;
}

/// 每级缩小对正数尺寸向下取整。窄边到 1 后复制同一行或列参与均值。
void CheckLayout(int width, int height, bool cube,
                 std::initializer_list<int> reds) {
  const auto original = Pattern(width, height, cube);
  const auto faces = cube ? 6 : 1;
  const auto bytes = material::MipBytes(original);
  Require(bytes == reds.size() * 4 * faces, "unexpected mip count");
  std::vector<uint8_t> pixels(bytes + 2, 0xa5);
  material::WriteMips(original, std::span(pixels).subspan(1, bytes));
  Require(pixels.front() == 0xa5 && pixels.back() == 0xa5,
          "out of bounds mip generation");
  size_t cursor = 1;
  for (int face = 0; face < faces; ++face)
    for (int value : reds)
      for (int channel = 0; channel < 4; ++channel)
        Require(pixels[cursor++] == value + channel + 32 * face,
                "wrong mip texel or cube face");
}

/// 无效图像或目标长度必须在写入前报错，调用者可直接丢弃候选场景。
void CheckRejected(SceneImage invalid, size_t length) {
  std::vector<uint8_t> dst(length, 0xa5);
  bool rejected = false;
  try {
    material::WriteMips(invalid, dst);
  } catch (const std::runtime_error&) {
    rejected = true;
  } catch (const std::length_error&) {
    rejected = true;
  }
  Require(rejected, "invalid material accepted");
  Require(std::all_of(dst.begin(), dst.end(), [](auto v) { return v == 0xa5; }),
          "invalid layout partially written");
}

// 制造 8×4 的 TXP4。每级选择不同的常量红色，让重新缩放最高层的错误可直接观察。
struct RomLevels {
  object::Bytes storage;
  object::ObjectFiles::Mip mip;

  // 目录和像素共用 storage，mip 仅借用目录，不应在归档析构后继续读。
  RomLevels(unsigned format, int levels) {
    storage.resize(12 + levels * 4);
    auto word = [&](size_t offset, unsigned value) {
      for (int byte = 0; byte < 4; ++byte)
        storage[offset + byte] = uint8_t(value >> (8 * byte));
    };
    word(0, 0x04505854);
    word(4, levels);
    size_t first = 0;
    for (int i = 0; i < levels; ++i) {
      unsigned width = 8 >> i, height = std::max(1, 4 >> i);
      unsigned stride = format == 6 ? 8 : 16;
      unsigned bytes = ((width + 3) / 4) * stride;
      size_t entry = storage.size();
      storage.resize(entry + 24 + bytes);
      word(12 + i * 4, entry);
      word(entry, 0x02505854);
      word(entry + 4, width);
      word(entry + 8, height);
      word(entry + 12, format);
      word(entry + 20, bytes);
      if (!i)
        first = entry + 24;
      for (unsigned j = 0; j < bytes; j += stride) {
        auto* block = storage.data() + entry + 24 + j;
        if (format == 11)
          block[0] = uint8_t(30 + i);
        else
          block[stride - 7] = uint8_t((i + 1) << 3);
      }
    }
    mip = {8,
           4,
           format,
           32,
           unsigned(levels),
           object::View(storage).subspan(first, format == 6 ? 16 : 32),
           storage};
  }

  // 与角色材质装载使用同一层级读取和 CPU 解码路径。
  SceneImage Read() const {
    object::Builder decoder;
    decoder.Image(0, mip.width, mip.height, mip.format, mip.data);
    SceneImage image = std::move(decoder.scene.images.front());
    object::ReadSourceMips(mip, image);
    return image;
  }
};

// 检查 BC 原始链及无压缩采样能力时的逐级展开，特别核实 MM 发丝显式采样的 LOD3。
void CheckRomChain(unsigned format, MipFormat gpu) {
  StageScene scene;
  scene.images.push_back(RomLevels(format, 4).Read());
  auto& image = scene.images.front();
  auto bytes = material::MipBytes(image);
  Require(image.mip_format == gpu && image.source_levels == 4 &&
              bytes == (format == 6 ? 40 : 80),
          "Incorrect BC mip metadata");
  object::Bytes copied(bytes);
  material::WriteMips(image, copied);
  auto rgba = object::ExpandBlocks(image, copied);
  Require(rgba.size() == 172 &&
              std::equal(image.rgba.begin(), image.rgba.end(), rgba.begin()) &&
              rgba[128] == (format == 11 ? 31 : 16) &&
              rgba[160] == (format == 11 ? 32 : 24) && rgba[168] == 33,
          "Authored mip lost in BC fallback");
  // 仅含 BC 链的舞台纹理也须能上传，且 CPU 展开后与附带第 0 级的角色纹理一致。
  StageScene stage;
  stage.images.push_back(image);
  auto& packed = stage.images.front();
  packed.rgba.clear();
  Require(material::MipBytes(packed) == copied.size(),
          "BC payload required a redundant base image");
  std::atomic_bool stop = false;
  auto payload = material::PrepareMips(stage, stop);
  Require(payload.front() == copied &&
              object::ExpandBlocks(packed, payload.front()) == rgba,
          "BC upload or fallback required a base image");
  const auto* original = image.source_mips.data();
  std::atomic_bool cancelled = false;
  auto uploaded = material::PrepareMips(scene, cancelled);
  Require(uploaded.front() == copied && uploaded.front().data() == original &&
              image.rgba.empty() && image.source_mips.empty() &&
              object::SourceMipBytes(image) == bytes,
          "Compressed chain copied or Live metadata lost");
}

/// 每面三层各填不同颜色。TXP5 最后两面为 -Z、+Z，上传时须整链交换。
void CheckCubeChain(unsigned format, MipFormat gpu) {
  constexpr unsigned kCount = 6 * 3;
  const unsigned block = format == 6 ? 8 : 16;
  object::Bytes data(12 + 4 * kCount);
  auto word = [&](size_t offset, unsigned value) {
    for (int i = 0; i < 4; ++i)
      data[offset + i] = uint8_t(value >> (8 * i));
  };
  word(0, 0x05505854);
  word(4, kCount);
  word(8, 6 * 256 + 3);
  for (unsigned i = 0; i < kCount; ++i) {
    const size_t offset = data.size();
    data.resize(offset + 24 + block);
    word(12 + 4 * i, unsigned(offset));
    word(offset, 0x02505854);
    word(offset + 4, 4 >> (i % 3));
    word(offset + 8, 4 >> (i % 3));
    word(offset + 12, format);
    word(offset + 20, block);
    data[offset + 24 + block - 7] = uint8_t((i + 1) << 3);
  }
  const auto cube = object::ObjectFiles::ReadCube(object::Reader{data}, 0);
  const auto base = cube.Decode();
  auto image = object::ReadStageCube(cube, {});
  Require(image.cube && image.mip_format == gpu && image.rgba.empty() &&
              material::MipBytes(image) == kCount * block,
          "Cube chain storage");
  object::Bytes packed(material::MipBytes(image));
  material::WriteMips(image, packed);
  auto rgba = object::ExpandBlocks(image, packed);
  Require(rgba.size() == 6 * 84, "Expanded cube chain size");
  constexpr unsigned kFaces[] = {0, 1, 2, 3, 5, 4};
  for (unsigned face = 0; face < 6; ++face) {
    for (unsigned i = 0; i < 3; ++i)
      Require(packed[(face * 3 + i + 1) * block - 7] ==
                  (kFaces[face] * 3 + i + 1) * 8,
              "Cube face or mip order changed");
    Require(std::equal(base.rgba.begin() + face * 64,
                       base.rgba.begin() + (face + 1) * 64,
                       rgba.begin() + face * 84),
            "Cube CPU fallback order changed");
  }
  StageFormats only_2d;
  only_2d.cube_bc1 = only_2d.cube_bc3 = false;
  Require(object::ReadStageCube(cube, only_2d).rgba == base.rgba,
          "2D support treated as native cube support");
  // 只破坏最后一面的末级长度，任何先前成功读取的面都不能混入回退结果。
  word(data.size() - block - 4, block - 1);
  Require(object::ReadStageCube(cube, {}).rgba == base.rgba,
          "Corrupt cube tail accepted");
  image.source_mips.pop_back();
  CheckRejected(std::move(image), kCount * block);
}

// 非完整链以最后一个原始级别补齐。预算跳过最前一级时，后续索引也要从实际首级开始。
void CheckMipFallback() {
  auto partial = RomLevels(6, 2).Read();
  object::Bytes rgba(material::MipBytes(partial));
  material::WriteMips(partial, rgba);
  Require(
      rgba.size() == 172 && rgba[0] == 8 && rgba[128] == 16 && rgba[168] == 16,
      "Partial mip tail regenerated from base");
  auto single = RomLevels(6, 1).Read();
  material::WriteMips(single, rgba);
  Require(rgba[168] == 8 && single.source_mips.empty(), "One-level fallback");
  RomLevels limited(6, 4);
  auto& mip = limited.mip;
  mip.data = mip.Level(1);
  mip.first = 1;
  mip.width = 4;
  mip.height = 2;
  auto clamped = limited.Read();
  rgba.resize(material::MipBytes(clamped));
  material::WriteMips(clamped, rgba);
  Require(rgba.size() == 44 && rgba[0] == 16 && rgba[40] == 33,
          "Mips rebased to wrong source level");
  auto invalid = RomLevels(9, 4).Read();
  invalid.source_mips.pop_back();
  CheckRejected(std::move(invalid), 80);
  auto mismatch = RomLevels(11, 4).Read();
  mismatch.source_levels = 3;
  CheckRejected(std::move(mismatch), 80);
}
}  // namespace

int main() {
  try {
    CheckRomChain(6, MipFormat::kBc1);
    CheckRomChain(9, MipFormat::kBc3);
    CheckRomChain(11, MipFormat::kBc5);
    CheckCubeChain(6, MipFormat::kBc1);
    CheckCubeChain(9, MipFormat::kBc3);
    CheckMipFallback();
    CheckLayout(1, 1, false, {0});
    CheckLayout(1, 4, false, {0, 4, 8, 12, 2, 10, 6});
    CheckLayout(4, 1, false, {0, 4, 8, 12, 2, 10, 6});
    CheckLayout(3, 2, false, {0, 4, 8, 12, 16, 20, 8});
    CheckLayout(2, 2, true, {0, 4, 8, 12, 6});
    CheckRejected({}, 0);
    CheckRejected(Pattern(2, 1, true), 72);
    CheckRejected(Pattern(1, 1), 3);
    CheckRejected(Pattern(2, 2), 21);
    auto missing = Pattern(2, 2, true);
    missing.rgba.pop_back();
    CheckRejected(missing, 120);
    std::cout
        << "Material mips: 5 layouts, 3 BC formats, 2 cube chains, fallback and invalid inputs passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
