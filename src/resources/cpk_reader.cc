#include "resources/cpk_reader.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <list>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <unordered_map>
#include <utility>

#include "cpk/mml_cpk.h"
#include "resources/cpk_index.h"

namespace anydiva {
namespace {
using std::size_t;
using std::uint64_t;
constexpr size_t kPageSize = 256u << 10;
#ifdef __ANDROID__
// 四个包同时挂载时，共保留最多 64 MiB 缓存页，游标借出的页另计。
constexpr size_t kCacheLimit = 16u << 20;
#else
constexpr size_t kCacheLimit = 96u << 20;
#endif
constexpr size_t kMaxCachedPages = 4096;
using Page = std::vector<char>;
using PageRef = std::shared_ptr<const Page>;

// 仅 extent 的原始标量需要随游标长期保留。所有位置均为相对于当前包起点的字节数。
struct Extent {
  uint64_t offset;
  uint64_t stored;
  std::optional<uint64_t> length;
};
}  // namespace

// 包索引完成后不再增减成员。页缓存和文件定位共用包锁，页内容发布后只读。
// 最后一个游标退出时才关闭归档，重新挂载不会使正在解码的旧流失效。
struct CpkReader::State {
  explicit State(const std::filesystem::path& file) : path(file), source(file) {
    Index();
  }

#ifndef _WIN32
  State(const std::filesystem::path& label, int borrowed_fd)
      : path(label), source(borrowed_fd) {
    Index();
  }
#endif

  void Index() {
    const auto header =
        ParseCpkHeader(source.Table(0, "CPK "), source.Length());
    const auto table = source.Table(header.toc_offset, "TOC ", header.toc_size);
    auto entries = ParseCpkToc(table, header);
    names.reserve(entries.size());
    locations.reserve(entries.size());
    for (auto& entry : entries) {
      if (entry.size != entry.extract_size || entry.size % 16 != 0)
        throw std::runtime_error("Unsupported CPK member layout: " +
                                 entry.name);
      locations.emplace(entry.name, Extent{entry.offset, entry.size, {}});
      names.push_back(std::move(entry.name));
    }
  }

  const std::filesystem::path path;
  std::vector<std::string> names;

  // 成员名由 AssetMount 的大小写折叠索引还原到实际 TOC 名字，此处不做跨包查找。
  Extent& Find(const std::string& name) {
    auto it = locations.find(name);
    if (it == locations.end())
      throw std::runtime_error("Missing CPK member: " + name);
    return it->second;
  }

  // 有效长度不含末页填充。只读最后一个块，不能让 tellg 或查询大小触发整段视频 I/O。
  uint64_t Length(Extent& e) {
    std::lock_guard lock(gate);
    if (!e.length) {
      if (!e.stored)
        return 0;
      std::array<char, 16> tail;
      const auto start = e.stored - tail.size();
      e.length = start + source.Read(e.offset, e.stored, start, tail);
    }
    return *e.length;
  }

  // 目录已检查成员互不重叠，因此物理页起点可直接作为包内缓存键。
  PageRef Fetch(Extent& e, uint64_t relative) {
    std::lock_guard lock(gate);
    if (relative >= e.length.value_or(e.stored))
      return {};
    const uint64_t key = e.offset + relative;
    if (const auto it = pages.find(key); it != pages.end()) {
      recent.splice(recent.begin(), recent, it->second);
      return it->second->second;
    }
    const auto count =
        static_cast<size_t>(std::min<uint64_t>(kPageSize, e.stored - relative));
    auto data = std::make_shared<Page>(count);
    data->resize(source.Read(e.offset, e.stored, relative, *data));
    if (relative + count == e.stored)
      e.length = relative + data->size();
    // 缓存预算只计持有的页。淘汰后仍被游标借用的只读页随游标自然释放。
    while (!recent.empty() &&
           (used + count > kCacheLimit || recent.size() >= kMaxCachedPages)) {
      const auto& oldest = recent.back();
      used -= oldest.second->capacity();
      pages.erase(oldest.first);
      recent.pop_back();
    }
    recent.emplace_front(key, data);
    try {
      pages.emplace(key, recent.begin());
    } catch (...) {
      recent.pop_front();
      throw;
    }
    used += data->capacity();
    return data;
  }

 private:
  mml::CpkSource source;
  std::unordered_map<std::string, Extent> locations;
  std::mutex gate;
  using PageList = std::list<std::pair<uint64_t, PageRef>>;
  PageList recent;
  std::unordered_map<uint64_t, PageList::iterator> pages;
  size_t used{};
};

namespace {
// streambuf 的 get 区仅支持读取。每个打开的流单独保留当前页和游标，不改共享页内容。
class MemberBuffer final : public std::streambuf {
 public:
  MemberBuffer(std::shared_ptr<CpkReader::State> state, Extent& entry)
      : state_(std::move(state)), entry_(entry) {}

 private:
  // 当前读指针位于页内，解除页绑定后 begin_ 本身就是下一次读取的绝对位置。
  uint64_t Position() const {
    return begin_ + (gptr() ? static_cast<uint64_t>(gptr() - eback()) : 0);
  }

  // 有效长度对同一挂载和成员不变。首次定位后不再为长度查询与其他游标争用包锁。
  off_type Length() {
    if (!length_)
      length_ = static_cast<off_type>(state_->Length(entry_));
    return *length_;
  }

  // 先检查相对位移，拒绝越界时不能丢弃当前页或移动读指针。
  pos_type seekoff(off_type off, std::ios::seekdir dir,
                   std::ios::openmode mode) override {
    if (!(mode & std::ios::in) ||
        (dir != std::ios::beg && dir != std::ios::cur && dir != std::ios::end))
      return pos_type(-1);
    if (dir == std::ios::cur && !off)
      return pos_type(Position());
    const auto length = Length();
    const auto base = dir == std::ios::beg ? 0
                      : dir == std::ios::end
                          ? length
                          : static_cast<off_type>(Position());
    if (off < -base || off > length - base)
      return pos_type(-1);
    const auto pos = static_cast<uint64_t>(base + off);
    // USM 建索引时会在同页重复定位到各个包头，避免为每次 seek 获取包锁。
    if (page_ && pos >= begin_ && pos - begin_ < page_->size()) {
      Bind(pos);
    } else {
      setg(nullptr, nullptr, nullptr);
      page_.reset();
      begin_ = pos;
    }
    return pos_type(pos);
  }

  pos_type seekpos(pos_type pos, std::ios::openmode mode) override {
    return seekoff(off_type(pos), std::ios::beg, mode);
  }

  // std::streambuf::setg 的接口要求 char*。禁用写入和替换字符的回退操作。
  void Bind(uint64_t pos) {
    auto* bytes = const_cast<char*>(page_->data());
    setg(bytes, bytes + (pos - begin_), bytes + page_->size());
  }

  // 只有跨页或第一次读取才需要向共享缓存申请页。最后一页可能短于磁盘范围。
  int_type underflow() override {
    const auto pos = Position();
    const auto start = pos - pos % kPageSize;
    auto next = state_->Fetch(entry_, start);
    if (!next || pos - start >= next->size())
      return traits_type::eof();
    page_ = std::move(next);
    begin_ = start;
    Bind(pos);
    return traits_type::to_int_type(*gptr());
  }

  std::shared_ptr<CpkReader::State> state_;
  Extent& entry_;
  std::optional<off_type> length_;
  PageRef page_;
  uint64_t begin_{};
};
}  // namespace

CpkReader::CpkReader(const std::filesystem::path& path)
    : state_(std::make_shared<State>(path)) {
}

#ifndef _WIN32
CpkReader::CpkReader(const std::filesystem::path& label, int borrowed_fd)
    : state_(std::make_shared<State>(label, borrowed_fd)) {
}
#endif

CpkReader::~CpkReader() = default;

const std::vector<std::string>& CpkReader::Names() const {
  return state_->names;
}

const std::filesystem::path& CpkReader::Path() const {
  return state_->path;
}

std::unique_ptr<std::streambuf> CpkReader::Open(const std::string& name) const {
  return std::make_unique<MemberBuffer>(state_, state_->Find(name));
}

std::uintmax_t CpkReader::Size(const std::string& name) const {
  return state_->Length(state_->Find(name));
}
}  // namespace anydiva
