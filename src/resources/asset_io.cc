#include "resources/asset_io.h"

#include <algorithm>
#include <atomic>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <stdexcept>
#include <unordered_map>
#include <utility>

#ifdef _WIN32
#include <windows.h>
#endif

#include "resources/cpk_reader.h"
#include "resources/loose_locale.h"
#include "resources/mod_lyrics.h"
#include "resources/mod_plan.h"
#include "resources/mod_source.h"

namespace anydiva {
namespace {
namespace fs = std::filesystem;
using Mount = AssetMount::Impl;
using Path = fs::path;
std::mutex registry_lock;
std::map<Path, std::weak_ptr<Mount>> mounts;
std::atomic<unsigned long long> serial{};
constexpr auto kTag = ".anydiva-mount-";

// 游戏的目录键按字节处理 ASCII 大小写，保留其他 UTF-8 字节。
std::string Name(const Path& path) {
  auto u = path.generic_u8string();
  return {u.begin(), u.end()};
}

std::string Fold(std::string value) {
  for (char& c : value) {
    if (c == '\\')
      c = '/';
    else if (c >= 'A' && c <= 'Z')
      c += 'a' - 'A';
  }
  return value;
}

// 数据挂载不暴露安装器、脚本和插件。参数是已折叠的逻辑名，只看最终后缀。
bool IsCodeFile(std::string_view key) {
  const auto dot = key.rfind('.');
  if (dot == key.npos)
    return false;
  const auto ext = key.substr(dot);
  return ext == ".dll" || ext == ".exe" || ext == ".com" || ext == ".bat" ||
         ext == ".cmd" || ext == ".ps1" || ext == ".asi";
}

// 普通文件查找按逻辑名区分音效和歌曲。只检查折叠后的游戏相对路径，
// 避免用户安装位置中的 _ps4 改变优先级。追加表走独立队列，不使用此规则。
bool SkipPs4Sound(std::string_view logical, std::string_view relative_root) {
  return logical.find("sound") != logical.npos &&
         logical.find("bgm") == logical.npos &&
         logical.find("song") == logical.npos &&
         (relative_root.find("_ps4") != relative_root.npos ||
          logical.find("_ps4") != logical.npos);
}

// Windows 联接点也可能跳出 include，不能只检查 symlink_status。
bool Plain(const Path& path) {
#ifdef _WIN32
  auto flags = GetFileAttributesW(path.c_str());
  return flags != INVALID_FILE_ATTRIBUTES &&
         !(flags & FILE_ATTRIBUTE_REPARSE_POINT);
#else
  std::error_code ec;
  auto state = fs::symlink_status(path, ec);
  return !ec && fs::exists(state) && !fs::is_symlink(state);
#endif
}

bool Regular(const Path& path, std::error_code& ec) {
  ec.clear();
  if (path.empty() || !fs::is_regular_file(path, ec))
    return false;
  auto current = fs::absolute(path, ec);
  if (ec)
    return false;
  while (!current.empty() && current != current.root_path()) {
    if (!Plain(current))
      return false;
    current = current.parent_path();
  }
  return true;
}

// 逐层验证被引用的子路径，禁止盘符、父路径和 Windows 备用数据流。
bool Inside(const Path& root, const Path& file) {
  auto relative = file.lexically_relative(root);
  if (relative.empty() || relative.is_absolute() || !Plain(root))
    return false;
  auto p = root;
  for (const auto& part : relative) {
    if (part == ".." || Name(part).find(':') != std::string::npos)
      return false;
    p /= part;
    if (!Plain(p))
      return false;
  }
  return true;
}

struct Entry {
  Path loose, base;
  CpkReader* archive = nullptr;
  std::string member;
  bool from_mod{};

  Path physical() const { return archive ? archive->Path() : loose; }
};

// 路径保留挂载标识，过期后不能意外回落到真实磁盘同名目录。
struct Address {
  bool virtual_path = false;
  std::shared_ptr<Mount> mount;
  std::string key;
};

Address Resolve(const Path& path) {
  static const auto marker = Path(kTag).native();
  if (path.native().find(marker) == Path::string_type::npos)
    return {};
  Address addr;
  addr.virtual_path = true;
  Path prefix;
  for (const auto& part : path) {
    if (part == "..")
      return addr;
    prefix /= part;
    if (!part.native().starts_with(marker))
      continue;
    const auto relative = path.lexically_relative(prefix);
    for (const auto& p : relative)
      if (p == ".." || p.has_root_name() ||
          Name(p).find(':') != std::string::npos)
        return addr;
    std::lock_guard lock(registry_lock);
    auto it = mounts.find(prefix);
    if (it != mounts.end())
      addr.mount = it->second.lock();
    addr.key = Fold(Name(relative));
    return addr;
  }
  return {};
}
}  // namespace

struct AssetMount::Impl {
  Path root;
  ModPlan mods;
  AssetOptions options;
  std::mutex overlay_mutex;
  std::map<std::string, std::weak_ptr<AssetMount>> overlays;
  std::vector<std::unique_ptr<CpkReader>> packages;
  std::unordered_map<std::string, Entry> files;
  std::map<std::string, std::set<std::string>, std::less<>> folders;
  size_t overrides = 0;
  std::size_t dlc_count = 0;
  std::size_t installed_dlc_count = 0;

  // 首次命中胜出，普通资源在整个归档粒度覆盖，不跨层合并 FARC 内容。
  bool Add(const std::string& logical, Entry entry) {
    auto key = Fold(logical);
    if (IsCodeFile(key) || !files.try_emplace(key, std::move(entry)).second)
      return false;
    auto pos = key.find_last_of('/');
    if (pos != key.npos) {
      folders[key.substr(0, pos)].insert(logical.substr(pos + 1));
      while ((pos = key.rfind('/', pos - 1)) != key.npos && pos)
        folders.try_emplace(key.substr(0, pos));
    }
    return true;
  }

  // 只索引 rom 及 shader 的普通文件。链接子树、安装器和 DLL 都不执行。
  void Directory(const Path& dir, const std::string& group,
                 std::string_view mod_root = {}) {
    if (!Plain(dir) || !fs::is_directory(dir))
      return;
    std::error_code ec;
    fs::recursive_directory_iterator it(
        dir, fs::directory_options::skip_permission_denied, ec),
        end;
    while (!ec && it != end) {
      auto path = it->path();
      if (!Plain(path))
        it.disable_recursion_pending();
      else if (it->is_regular_file(ec)) {
        const auto logical = group + "/" + Name(path.lexically_relative(dir));
        if ((mod_root.empty() || !SkipPs4Sound(Fold(logical), mod_root)) &&
            Add(logical, {path, dir, nullptr, {}, !mod_root.empty()}))
          ++overrides;
      }
      it.increment(ec);
    }
    if (ec)
      throw fs::filesystem_error("Cannot index ROM directory", dir, ec);
  }

  // 原版先选语言根，同一物理名再按包优先级。普通音效不回退到 PS4。
  void Packages(const Path& game, const AssetOptions& options) {
    std::unordered_map<std::string, Entry> physical;
    for (const char* file : {"diva_dlc00_region.cpk", "diva_dlc00.cpk",
                             "diva_main_region.cpk", "diva_main.cpk"}) {
      if (!AssetIsFile(game / file)) {
        if (std::string_view(file) == "diva_main.cpk")
          throw std::runtime_error("Missing diva_main.cpk");
        continue;
      }
      const bool dlc = std::string_view(file).starts_with("diva_dlc");
      if (dlc) {
        ++installed_dlc_count;
        if (!options.dlc)
          continue;
      }
      auto& pack =
          packages.emplace_back(std::make_unique<CpkReader>(game / file));
      if (dlc)
        ++dlc_count;
      for (const auto& name : pack->Names())
        physical.try_emplace(Fold(name), Entry{{}, {}, pack.get(), name});
    }
    for (auto prefix : AssetPrefixes(options.language, options.dlc)) {
      if (!prefix.empty())
        prefix += '/';
      for (const auto& [key, entry] : physical) {
        if (!key.starts_with(prefix))
          continue;
        const auto logical = key.substr(prefix.size());
        if (!logical.starts_with("rom/") && !logical.starts_with("shader/"))
          continue;
        if (SkipPs4Sound(logical, prefix))
          continue;
        Add(logical, entry);
      }
    }
  }
};

namespace {
// 返回的指针只借用当前 Address 保持的不可变挂载。
const Entry* Find(const Address& addr) {
  if (!addr.mount)
    return nullptr;
  auto at = addr.mount->files.find(addr.key);
  if (at == addr.mount->files.end())
    return nullptr;
  const auto& source = at->second;
  if (!source.archive && !Inside(source.base, source.loose))
    return nullptr;
  return &source;
}

// 同名追加表使用真实物理路径，防止普通优先级将低层表再次定向到高层。
std::vector<Path> Tables(const Address& addr,
                         const std::vector<std::string>& keys) {
  std::vector<Path> results;
  if (!addr.mount)
    return results;
  const auto& roots = addr.mount->mods.roots;
  for (auto it = roots.rbegin(); it != roots.rend(); ++it) {
    for (const auto& key : keys) {
      if (IsCodeFile(key))
        continue;
      auto file = *it / std::u8string(key.begin(), key.end());
      if (Inside(*it, file) && AssetIsFile(file))
        results.push_back(file);
    }
  }
  return results;
}

// 散装库的通用层已合入 rom。语言图集仍分散在不同平台目录，需要逐文件回退。
// 只读明确的语言层下的 2d，不能用它们的 pv_db.txt 覆盖当前曲库。
std::vector<Path> LanguageArtLayers(const Path& rom,
                                    std::string_view language) {
  if (rom.empty() || language == "base")
    return {};
  const auto parent =
      Fold(Name(rom.filename())) == "rom" ? rom.parent_path() : rom;
  const auto suffix = "_" + std::string(language);
  const auto prefixes = AssetPrefixes(language, false);
  std::vector<Path> layers;
  auto collect = [&](const Path& base) {
    for (const auto& prefix : prefixes) {
      if (!prefix.ends_with(suffix) && !prefix.ends_with("_en"))
        continue;
      const auto art = base / prefix / "rom" / "2d";
      std::error_code ec;
      if (Inside(base, art) && fs::is_directory(art, ec))
        layers.push_back(art);
    }
  };
  collect(parent);
  if (layers.empty() && Fold(Name(parent.filename())) == "steam_dlc")
    collect(parent.parent_path() / "diva_main");
  return layers;
}
}  // namespace

// 未挂载的旧式调用方只接受单个目录，返回同一顺序中的第一层。
Path LooseLanguageArt(const Path& rom, std::string_view language) {
  try {
    const auto layers = LanguageArtLayers(rom, language);
    return layers.empty() ? Path{} : layers.front();
  } catch (const std::invalid_argument&) {
    return {};
  }
}

AssetMount::AssetMount(std::shared_ptr<Impl> impl) : impl_(std::move(impl)) {
}

AssetMount::~AssetMount() {
  std::lock_guard lock(registry_lock);
  mounts.erase(impl_->root.parent_path());
}

const Path& AssetMount::Root() const {
  return impl_->root;
}

std::size_t AssetMount::DlcCount() const {
  return impl_->dlc_count;
}

std::size_t AssetMount::InstalledDlcCount() const {
  return impl_->installed_dlc_count;
}

std::shared_ptr<AssetMount> AssetMount::LanguageOverlay(
    std::string_view language) const {
  if (language == impl_->options.language)
    return {};
  auto options = impl_->options;
  options.language = language;
  // 菜单、标题和 HUD 可跨线程请求同一语言。只持弱引用，离开该语言后允许释放包和缓存。
  std::lock_guard lock(impl_->overlay_mutex);
  auto& slot = impl_->overlays[options.language];
  if (auto active = slot.lock())
    return active;
  auto overlay = MountAssets(impl_->root.parent_path().parent_path(), options);
  slot = overlay;
  return overlay;
}

const std::vector<std::string>& AssetMount::Warnings() const {
  return impl_->mods.warnings;
}

std::string AssetMount::Summary() const {
  return std::to_string(impl_->packages.size()) + " CPK, " +
         std::to_string(impl_->mods.includes.size()) + " mod includes, " +
         std::to_string(impl_->mods.roots.size()) + " roots, " +
         std::to_string(impl_->mods.StringCount()) + " strings, " +
         std::to_string(impl_->files.size()) + " assets";
}

std::shared_ptr<AssetMount> MountAssets(const Path& path,
                                        const AssetOptions& options) {
  if (path.empty())
    throw std::invalid_argument("Empty asset root");
  auto game = fs::absolute(path).lexically_normal();
  if (Fold(Name(game.filename())) == "diva_main.cpk")
    game = game.parent_path();
  if (!Plain(game) || !fs::is_directory(game))
    throw std::runtime_error("Invalid asset root: " + Name(game));
  auto impl = std::make_shared<Mount>();
  const auto id = game / (std::string(kTag) + std::to_string(++serial));
  impl->root = id / "rom";
  impl->options = options;
  if (options.mods) {
    impl->mods =
        ReadModPlan(game, options.language, options.mods_dir, options.dlc);
    for (const auto& include : impl->mods.roots) {
      auto relative = include.lexically_relative(game);
      if (!options.mods_dir.empty() &&
          (relative.empty() || *relative.begin() == "..")) {
        // 显式外部模组可在其它盘符，按其自己的模组根计算相对名。
        relative = include.lexically_relative(
            fs::absolute(options.mods_dir).lexically_normal());
      }
      const auto root = Fold(Name(relative));
      impl->Directory(include / "rom", "rom", root);
      impl->Directory(include / "shader", "shader", root);
    }
  }
  if (AssetIsFile(game / "diva_main.cpk"))
    impl->Packages(game, options);
  else {
    const auto loose = AssetIsFile(game / "pv_db.txt") ? game : game / "rom";
    // 高优先模组已入表，补上本地化图集再补基础文件，避免通用日文图覆盖简中图。
    for (const auto& art : LanguageArtLayers(loose, options.language))
      impl->Directory(art, "rom/2d");
    impl->Directory(loose, "rom");
    impl->Directory(game / "shader", "shader");
  }
  auto mount = std::make_shared<AssetMount>(impl);
  std::lock_guard lock(registry_lock);
  mounts.emplace(id, impl);
  return mount;
}

bool IsMountedAsset(const Path& path) {
  return bool(Resolve(path).mount);
}

bool AssetIsFile(const Path& path, std::error_code& ec) {
  auto addr = Resolve(path);
  if (!addr.virtual_path)
    return Regular(path, ec);
  ec.clear();
  return Find(addr) != nullptr;
}

bool AssetIsFile(const Path& path) {
  std::error_code ec;
  return AssetIsFile(path, ec);
}

// 预检查不得在 UI 线程读取整个视频，包内物理长度也不能替代可读字节数。
bool AssetAvailable(const Path& path) {
  if (path.empty())
    return false;
  const auto addr = Resolve(path);
  std::error_code ec;
  if (!addr.virtual_path)
    return Regular(path, ec) && fs::file_size(path, ec) > 0 && !ec;
  const auto* entry = Find(addr);
  return entry &&
         (entry->archive || (fs::file_size(entry->loose, ec) > 0 && !ec));
}

bool AssetIsDirectory(const Path& path, std::error_code& ec) {
  auto addr = Resolve(path);
  if (!addr.virtual_path)
    return fs::is_directory(path, ec) && Plain(path);
  ec.clear();
  return addr.mount && addr.mount->folders.contains(addr.key);
}

bool AssetIsDirectory(const Path& path) {
  std::error_code ec;
  return AssetIsDirectory(path, ec);
}

std::uintmax_t AssetSize(const Path& path, std::error_code& ec) {
  auto addr = Resolve(path);
  if (!addr.virtual_path)
    return fs::file_size(path, ec);
  ec.clear();
  if (const auto* e = Find(addr)) {
    if (!e->archive)
      return fs::file_size(e->loose, ec);
    try {
      return e->archive->Size(e->member);
    } catch (const std::exception&) {
      ec = std::make_error_code(std::errc::io_error);
    }
  } else
    ec = std::make_error_code(std::errc::no_such_file_or_directory);
  return std::uintmax_t(-1);
}

std::uintmax_t AssetSize(const Path& path) {
  std::error_code ec;
  auto size = AssetSize(path, ec);
  if (ec)
    throw fs::filesystem_error("Asset size", path, ec);
  return size;
}

fs::file_time_type AssetTime(const Path& path, std::error_code& ec) {
  auto addr = Resolve(path);
  if (!addr.virtual_path)
    return fs::last_write_time(path, ec);
  if (const auto* e = Find(addr))
    return fs::last_write_time(e->physical(), ec);
  ec = std::make_error_code(std::errc::no_such_file_or_directory);
  return fs::file_time_type::min();
}

fs::file_time_type AssetTime(const Path& path) {
  std::error_code ec;
  auto time = AssetTime(path, ec);
  if (ec)
    throw fs::filesystem_error("Asset timestamp", path, ec);
  return time;
}

std::vector<Path> AssetFiles(const Path& directory) {
  auto addr = Resolve(directory);
  std::vector<Path> result;
  if (!addr.virtual_path) {
    std::error_code ec;
    for (fs::directory_iterator it(directory, ec), end; !ec && it != end;
         it.increment(ec))
      if (AssetIsFile(it->path()))
        result.push_back(it->path());
  } else if (addr.mount) {
    auto at = addr.mount->folders.find(addr.key);
    if (at != addr.mount->folders.end())
      for (const auto& file : at->second)
        result.push_back(directory / std::u8string(file.begin(), file.end()));
  }
  return result;
}

std::vector<Path> AssetTables(const Path& path) {
  auto addr = Resolve(path);
  const auto slash = addr.key.rfind('/');
  if (slash == std::string::npos)
    return {};
  return Tables(addr, {addr.key.substr(0, slash + 1) + "mod_" +
                       addr.key.substr(slash + 1)});
}

std::vector<Path> AssetPvTables(const Path& root) {
  return Tables(Resolve(root), {"rom/mod_pv_db.txt", "rom/mod_pv_field.txt"});
}

std::vector<Path> mod_lyrics::Candidates(const Path& root, int pv) {
  if (pv <= 0)
    return {};
  // 与 PV 追加表共用挂载边界检查。只在已启用的根查询数字文件名，不扫描模组目录。
  const auto stem = "lyrics_eden/" + std::to_string(pv);
  std::vector<std::string> names;
  for (const auto* suffix : {"", "_tw", "_cn", "_en2", "_jp"})
    names.push_back(stem + suffix + ".toml");
  auto files = Tables(Resolve(root), names);
  std::reverse(files.begin(), files.end());
  return files;
}

std::string AssetLabel(const Path& root, std::string_view group, int id) {
  auto addr = Resolve(root);
  return addr.mount ? addr.mount->mods.Lookup(group, id) : std::string{};
}

// 与曲库共享挂载时的只读快照，不在逐帧渲染或切镜时重复访问配置文件。
CameraSettings ReadCameraSettings(const Path& root) {
  const auto addr = Resolve(root);
  return addr.mount ? addr.mount->mods.camera : CameraSettings{};
}

bool IsModAsset(const Path& path) {
  const auto addr = Resolve(path);
  const auto* file = Find(addr);
  return file && file->from_mod;
}

std::string AssetSource(const Path& path) {
  auto addr = Resolve(path);
  if (!addr.virtual_path)
    return AssetIsFile(path) ? Name(path) : std::string{};
  auto* e = Find(addr);
  if (!e)
    return {};
  return Name(e->physical()) + (e->archive ? "!/" + e->member : "");
}

AssetInput::AssetInput() : std::istream(nullptr) {
}

AssetInput::AssetInput(const Path& path, std::ios::openmode mode)
    : AssetInput() {
  open(path, mode);
}

AssetInput::~AssetInput() = default;

void AssetInput::open(const Path& path, std::ios::openmode mode) {
  if (buffer_ || (mode & (std::ios::out | std::ios::trunc | std::ios::app))) {
    setstate(failbit);
    return;
  }
  auto addr = Resolve(path);
  auto* e = Find(addr);
  if (e && e->archive)
    buffer_ = e->archive->Open(e->member);
  else if (!addr.virtual_path || e) {
    const auto& file = e ? e->loose : path;
    std::error_code ec;
    auto stream = std::make_unique<std::filebuf>();
    if (Regular(file, ec) && stream->open(file, mode | std::ios::in))
      buffer_ = std::move(stream);
  }
  if (!buffer_) {
    setstate(failbit);
    return;
  }
  rdbuf(buffer_.get());
  clear();
  if (mode & std::ios::ate)
    seekg(0, std::ios::end);
}

void AssetInput::close() {
  rdbuf(nullptr);
  buffer_.reset();
}
}  // namespace anydiva
