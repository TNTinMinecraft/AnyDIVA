#ifndef ANYDIVA_SRC_RESOURCES_ASSET_IO_H_
#define ANYDIVA_SRC_RESOURCES_ASSET_IO_H_

#include <cstddef>
#include <filesystem>
#include <istream>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace anydiva {
struct AssetOptions {
  /// 资源根使用 base（日语）、cn、tw、en、kr、fr、it、ge、sp，不直接使用界面别名。
  std::string language = "cn";
  bool dlc = true;
  bool mods = true;
  std::filesystem::path mods_dir;
};

/// 挂载对象由 ROM 持有。虚拟路径只在此次挂载内有效，实际包和模组目录保持只读。
class AssetMount {
 public:
  struct Impl;
  explicit AssetMount(std::shared_ptr<Impl> impl);
  ~AssetMount();
  AssetMount(const AssetMount&) = delete;
  AssetMount& operator=(const AssetMount&) = delete;

  /// 返回可交给所有资源读取器的 rom 根。不能把虚拟路径写入偏好文件。
  const std::filesystem::path& Root() const;
  /// 本次挂载成功打开的独立 Steam DLC 包数，散装 ROM 和禁用 DLC 时为零。
  std::size_t DlcCount() const;
  /// 游戏根下实存的独立 DLC 包数。关闭 DLC 时只检查文件，不打开归档。
  std::size_t InstalledDlcCount() const;
  /// 切换语言时为 CPK 或解包模组建立独立视图。同语言返回空，不改变播放线程借用的路径。
  std::shared_ptr<AssetMount> LanguageOverlay(std::string_view language) const;
  /// 来源计数和非致命配置错误，供启动诊断使用。
  std::string Summary() const;
  const std::vector<std::string>& Warnings() const;

 private:
  std::shared_ptr<Impl> impl_;
};

/// 接受解包目录、游戏根或 diva_main.cpk。模组重载创建新挂载，不覆盖播放线程的旧索引。
std::shared_ptr<AssetMount> MountAssets(const std::filesystem::path& path,
                                        const AssetOptions& options = {});

#ifndef _WIN32
class CpkReader;

/// 来自文档选择器的原始包。组装完成后供曲库和语言视图共享，不依赖真实目录。
class CpkFiles {
 public:
  /// 返回后即可关闭原描述符。只登记已安装但未启用的 DLC 时传入 -1。
  void Add(const std::string& name, int borrowed_fd);

 private:
  friend struct AssetMount::Impl;
  struct File {
    std::shared_ptr<CpkReader> archive;
    std::filesystem::file_time_type modified{};
  };
  std::map<std::string, File, std::less<>> files_;
};

/// 仅挂载宿主提供的包，不扫描磁盘或加载模组。
std::shared_ptr<AssetMount> MountAssets(std::shared_ptr<const CpkFiles> files,
                                        const AssetOptions& options = {});
#endif

/// 对松散文件使用文件缓冲区，对包成员使用独立的只读游标，支持二进制随机定位和行读取。
class AssetInput : public std::istream {
 public:
  AssetInput();
  explicit AssetInput(const std::filesystem::path& path,
                      std::ios::openmode mode = std::ios::in);
  ~AssetInput() override;
  void open(const std::filesystem::path& path,
            std::ios::openmode mode = std::ios::in);
  void close();

  bool is_open() const { return buffer_ != nullptr; }

 private:
  std::unique_ptr<std::streambuf> buffer_;
};

/// 文件查询与打开采用相同的覆盖规则。符号链接与重解析点不作为资源。
bool AssetIsFile(const std::filesystem::path& path);
/// 菜单和加载前检查只查询 CPK 索引。松散文件同时检查长度，实际解码时再校验包成员。
bool AssetAvailable(const std::filesystem::path& path);
bool AssetIsFile(const std::filesystem::path& path, std::error_code& ec);
bool AssetIsDirectory(const std::filesystem::path& path);
bool AssetIsDirectory(const std::filesystem::path& path, std::error_code& ec);
/// 返回读取至 EOF 的有效字节数，而非包中占用的磁盘范围。
std::uintmax_t AssetSize(const std::filesystem::path& path);
std::uintmax_t AssetSize(const std::filesystem::path& path,
                         std::error_code& ec);
std::filesystem::file_time_type AssetTime(const std::filesystem::path& path);
std::filesystem::file_time_type AssetTime(const std::filesystem::path& path,
                                          std::error_code& ec);
/// 返回当前目录有效文件的完整逻辑路径，不含子目录和重复覆盖项。
std::vector<std::filesystem::path> AssetFiles(
    const std::filesystem::path& directory);
/// 不包含本体和 mdata。仅按低到高顺序返回 mod_ 追加表。
std::vector<std::filesystem::path> AssetTables(
    const std::filesystem::path& path);
/// 同一层的 mod_pv_db 与 mod_pv_field 必须相邻，只有单表的层也需保留。
std::vector<std::filesystem::path> AssetPvTables(
    const std::filesystem::path& root);
/// 查询配置选定语言的模组字符串。缺失时返回空字符串。
std::string AssetLabel(const std::filesystem::path& root,
                       std::string_view group, int id);
/// 返回所选的物理来源，包内资源同时标明归档与成员名。
std::string AssetSource(const std::filesystem::path& path);
/// 只在已挂载的虚拟路径上为真。
bool IsMountedAsset(const std::filesystem::path& path);
}  // namespace anydiva
#endif  // ANYDIVA_SRC_RESOURCES_ASSET_IO_H_
