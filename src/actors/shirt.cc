#include "actors/shirt.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <mutex>
#include <stdexcept>
#include <system_error>
#include <utility>

#ifdef _WIN32
#include <io.h>
#include <windows.h>
#else
#include <unistd.h>
#endif

#include <zlib.h>

#include "sprites/sprites.h"

namespace anydiva {
namespace {
namespace fs = std::filesystem;
constexpr int kPixels = kShirtSize * kShirtSize;
constexpr std::size_t kFaceBytes = kPixels * sizeof(ShirtPixel);
constexpr std::array<std::uint8_t, 8> kMagic{'A', 'D', 'S', 'H',
                                             'I', 'R', 'T', 1};
static_assert(sizeof(ShirtPixel) == 4);

// 自定义图像键从高位起编号，与普通 ROM 纹理、预设 BODY 以及立方贴图的键域分离。
// 每次绑定新目录或成功保存才推进版本，不依赖文件系统时间戳精度。
struct Store {
  std::mutex mutex;
  fs::path directory;
  std::uint64_t next = std::uint64_t{1} << 52;
  std::array<std::uint64_t, kShirtSlots> revision{};

  Store() { Invalidate(); }

  void Invalidate() {
    for (auto& value : revision)
      value = next++;
  }

  fs::path File(int slot) const {
    return directory /
           ("shirt-" + std::string(1, char('A' + slot)) + ".adshirt");
  }
};

Store& Storage() {
  static Store store;
  return store;
}

void CheckSlot(int slot) {
  if (slot < 0 || slot >= kShirtSlots)
    throw std::out_of_range("Invalid shirt slot");
}

// 尺寸固定，压缩块包含两面用户的 RGBA 笔迹及 zlib 校验值，不包含游戏纹理与工具图。
std::vector<std::uint8_t> Encode(const ShirtDesign& design) {
  std::vector<std::uint8_t> raw(2 * kFaceBytes);
  for (int side = 0; side < 2; ++side) {
    if (design.sides[side].size() != kPixels)
      throw std::invalid_argument("Invalid shirt canvas dimensions");
    std::memcpy(raw.data() + side * kFaceBytes, design.sides[side].data(),
                kFaceBytes);
  }
  uLongf size = compressBound(uLong(raw.size()));
  std::vector<std::uint8_t> data(kMagic.size() + size);
  std::copy(kMagic.begin(), kMagic.end(), data.begin());
  if (compress2(data.data() + kMagic.size(), &size, raw.data(),
                uLong(raw.size()), Z_BEST_SPEED) != Z_OK)
    throw std::runtime_error("Cannot encode shirt");
  data.resize(kMagic.size() + size);
  return data;
}

// 原子替换同目录中的单个设计。只有独占创建临时文件成功后才有权在异常时删除它。
void WriteDesign(const fs::path& path, const std::vector<std::uint8_t>& data) {
  auto tmp = path;
#ifdef _WIN32
  tmp += "." + std::to_string(GetCurrentProcessId()) + ".tmp";
  auto* out = _wfopen(tmp.c_str(), L"wbx");
#else
  tmp += "." + std::to_string(getpid()) + ".tmp";
  auto* out = std::fopen(tmp.c_str(), "wbx");
#endif
  if (!out)
    throw std::runtime_error("Cannot create temporary shirt design");
  bool ok = std::fwrite(data.data(), 1, data.size(), out) == data.size() &&
            std::fflush(out) == 0;
#ifdef _WIN32
  ok = ok && _commit(_fileno(out)) == 0;
#else
  ok = ok && fsync(fileno(out)) == 0;
#endif
  ok = std::fclose(out) == 0 && ok;
  std::error_code error;
#ifdef _WIN32
  ok = ok && MoveFileExW(tmp.c_str(), path.c_str(),
                         MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
#else
  if (ok)
    fs::rename(tmp, path, error);
  ok = ok && !error;
#endif
  if (!ok) {
    fs::remove(tmp, error);
    throw std::runtime_error("Cannot replace shirt design");
  }
}

// 使用基础 BODY 自身的织物明暗。画布的上边朝向衣领，材质的 v 从下往上。
// 设计区域宽高来自 nswgam_tshirtsedit 的两张 guide 遮罩，边缘保留袖口和下摆。
void PrintSide(SceneImage& image, int side, const ShirtDesign::Side& ink) {
  if (ink.size() != kPixels)
    throw std::invalid_argument("Invalid shirt canvas dimensions");
  const int half = image.width / 2;
  const int width = (side == 0 ? 849 : 818) * half / 1024;
  const int height = (side == 0 ? 818 : 808) * image.height / 1024;
  const int left = half * side + (half - width) / 2;
  const int bottom = image.height * 24 / 1024;
  for (int y = 0; y < height; ++y) {
    const int row = (height - y - 1) * kShirtSize / height;
    auto* out = image.rgba.data() + ((bottom + y) * image.width + left) * 4;
    for (int x = 0; x < width; ++x, out += 4) {
      auto& p = ink[row * kShirtSize + x * kShirtSize / width];
      if (!p[3])
        continue;
      for (int channel = 0; channel < 3; ++channel) {
        const int tint = (int(out[channel]) * p[channel] + 127) / 255;
        out[channel] = std::uint8_t(
            (out[channel] * (255 - p[3]) + tint * p[3] + 127) / 255);
      }
    }
  }
}
}  // namespace

std::string ShirtKey(std::string_view outfit, int slot) {
  CheckSlot(slot);
  const auto suffix = outfit.find('+');
  auto base = outfit.substr(0, suffix);
  const auto separator = base.find(':', 4);
  if (separator == base.npos || base.size() != separator + 3 ||
      base.substr(separator + 1).find_first_not_of("0123456789") != base.npos)
    throw std::invalid_argument("Invalid shirt outfit");
  auto result = std::string(base.substr(0, separator + 1)) +
                std::to_string(kShirtFirstDesign + slot);
  if (suffix != outfit.npos)
    result.append(outfit.substr(suffix));
  return result;
}

int ShirtSlot(std::string_view outfit) noexcept {
  auto key = outfit.substr(0, outfit.find('+'));
  if (key.size() < 8 || key[3] != ':' || key[key.size() - 3] != ':')
    return -1;
  const auto print = key.substr(key.size() - 2);
  if (print.find_first_not_of("0123456789") != print.npos)
    return -1;
  int slot = (print[0] - '0') * 10 + (print[1] - '0') - kShirtFirstDesign;
  return slot >= 0 && slot < kShirtSlots ? slot : -1;
}

void SetShirtDirectory(const fs::path& directory) {
  auto& store = Storage();
  std::lock_guard lock(store.mutex);
  store.directory = directory;
  store.Invalidate();
}

std::uint64_t ShirtRevision(int slot) {
  if (slot == -1)
    return 0;
  CheckSlot(slot);
  auto& store = Storage();
  std::lock_guard lock(store.mutex);
  return store.revision[slot];
}

ShirtDesign LoadShirt(int slot) {
  CheckSlot(slot);
  std::vector<std::uint8_t> data;
  {
    auto& store = Storage();
    std::lock_guard lock(store.mutex);
    if (store.directory.empty())
      return {};
    auto path = store.File(slot);
    if (!fs::exists(path))
      return {};
    if (!fs::is_regular_file(fs::symlink_status(path)))
      throw std::runtime_error("Invalid shirt design file");
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    const auto size = file.tellg();
    if (size <= std::streamoff(kMagic.size()) ||
        size > std::streamoff(compressBound(2 * kFaceBytes) + kMagic.size()))
      throw std::runtime_error("Invalid shirt design size");
    data.resize(std::size_t(size));
    if (!file.seekg(0).read(reinterpret_cast<char*>(data.data()), size))
      throw std::runtime_error("Truncated shirt design");
  }
  std::vector<std::uint8_t> raw(2 * kFaceBytes);
  uLongf count = uLongf(raw.size());
  if (!std::equal(kMagic.begin(), kMagic.end(), data.begin()) ||
      uncompress(raw.data(), &count, data.data() + kMagic.size(),
                 uLong(data.size() - kMagic.size())) != Z_OK ||
      count != raw.size())
    throw std::runtime_error("Corrupt shirt design");
  ShirtDesign design;
  for (int side = 0; side < 2; ++side)
    std::memcpy(design.sides[side].data(), raw.data() + side * kFaceBytes,
                kFaceBytes);
  return design;
}

void SaveShirt(int slot, const ShirtDesign& design) {
  CheckSlot(slot);
  const auto encoded = Encode(design);
  auto& store = Storage();
  std::lock_guard lock(store.mutex);
  if (store.directory.empty())
    throw std::runtime_error("No shirt directory configured");
  fs::create_directories(store.directory);
  WriteDesign(store.File(slot), encoded);
  store.revision[slot] = store.next++;
}

SceneImage CustomShirtImage(const fs::path& rom, const ShirtDesign& design) {
  auto image = ShirtImage(rom, 0);
  if (image.width != image.height * 2 || image.height < 128 ||
      image.rgba.size() != std::size_t(image.width) * image.height * 4)
    throw std::runtime_error("Invalid shirt BODY dimensions");
  PrintSide(image, 0, design.sides[0]);
  PrintSide(image, 1, design.sides[1]);
  return image;
}

SceneImage CustomShirtImage(const fs::path& rom, int slot) {
  // 用户文件损坏不能阻止整首 MV 播放。编辑器另行读取时仍报告原始错误，避免覆盖。
  ShirtDesign design;
  try {
    design = LoadShirt(slot);
  } catch (const std::runtime_error&) {
    return ShirtImage(rom, 0);
  }
  return CustomShirtImage(rom, design);
}

void ShirtDesign::Stroke(int side, int x0, int y0, int x1, int y1, int radius,
                         ShirtPixel pixel) {
  auto& data = sides.at(side);
  if (data.size() != kPixels)
    throw std::invalid_argument("Invalid shirt canvas dimensions");
  radius = std::clamp(radius, 1, 64);
  x0 = std::clamp(x0, 0, kShirtSize - 1);
  y0 = std::clamp(y0, 0, kShirtSize - 1);
  x1 = std::clamp(x1, 0, kShirtSize - 1);
  y1 = std::clamp(y1, 0, kShirtSize - 1);
  const int steps = std::max(1, std::max(std::abs(x1 - x0), std::abs(y1 - y0)));
  for (int i = 0; i <= steps; ++i) {
    int x = x0 + (x1 - x0) * i / steps;
    int y = y0 + (y1 - y0) * i / steps;
    for (int j = std::max(0, y - radius);
         j <= std::min(kShirtSize - 1, y + radius); ++j) {
      const int dx = int(std::sqrt(radius * radius - (j - y) * (j - y)));
      const int left = std::max(0, x - dx);
      const int right = std::min(kShirtSize - 1, x + dx);
      std::fill_n(data.begin() + j * kShirtSize + left, right - left + 1,
                  pixel);
    }
  }
}

void ShirtDesign::Fill(int side, int x, int y, ShirtPixel pixel,
                       std::span<const std::uint8_t> mask) {
  auto& data = sides.at(side);
  if (!mask.empty() && mask.size() != kPixels)
    throw std::invalid_argument("Invalid shirt mask dimensions");
  if (data.size() != kPixels || x < 0 || y < 0 || x >= kShirtSize ||
      y >= kShirtSize)
    return;
  const auto seed = data[y * kShirtSize + x];
  if (seed == pixel)
    return;
  // 入队即染色，同一像素最多访问一次，不以递归深度限制大面积填充。
  std::vector<int> todo;
  auto add = [&](int index) {
    // 遮罩是连通边界。事后只擦除外围会让填色绕过已画到领口或袖口的边线。
    if ((mask.empty() || mask[index] >= 128) && data[index] == seed) {
      data[index] = pixel;
      todo.push_back(index);
    }
  };
  add(y * kShirtSize + x);
  while (!todo.empty()) {
    int i = todo.back();
    todo.pop_back();
    if (i % kShirtSize)
      add(i - 1);
    if (i % kShirtSize + 1 < kShirtSize)
      add(i + 1);
    if (i >= kShirtSize)
      add(i - kShirtSize);
    if (i + kShirtSize < kPixels)
      add(i + kShirtSize);
  }
}
}  // namespace anydiva
