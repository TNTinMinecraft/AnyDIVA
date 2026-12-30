#ifndef ANYDIVA_SRC_RESOURCES_ROM_H_
#define ANYDIVA_SRC_RESOURCES_ROM_H_

#include <array>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace anydiva {
struct AssetOptions;
class AssetMount;
class CpkFiles;

using SlotNames = std::map<int, std::string>;
using TableRow = std::map<std::string, std::string>;
using FieldTable = std::map<int, TableRow>;

/// MOVIE_DISP 控制显示方式，movie_surface 决定全屏图层在场景前还是后。
/// kTextureOnly 仍解码并更新舞台视频纹理，隐藏全屏图层。
enum class VideoLayer { kHidden, kFull, kBack, kFront, kTextureOnly };

/// pv_db.eyes_base_adjust_type 指定眼球俯仰采用的基准。未指定时使用 DIRECTION。
enum class EyeAdjustment : unsigned char { kDirection, kClearance, kOff };

/// 同曲各难度独立保存脚本路径、动作槽与场次覆盖项。缺文件的入口保留供诊断。
struct Chart {
  std::string label;
  std::filesystem::path path;
  std::string level;
  bool exists = false;
  bool slide = false;  ///< 本变体的 attribute.slide，不影响同曲其他谱面。
  int version = -1;    ///< 原始 difficulty 的版本。未标明时保留可选性。
  SlotNames motion_overrides;
  FieldTable field_overrides;
  /// 42 和 47 共用的手持槽。挂载时按整张难度表选择，保留空洞和零号槽。
  SlotNames hand_items;
  // 编辑特效按整表选取。挂载后保存当前难度实际使用的槽号与低优先级槽集合。
  std::map<int, int> edit_effects;
  std::set<int> edit_effect_low;
  int field_length{-1};  ///< 专用场表最高索引，缺少长度声明才沿用通用表。
  /// 难度记录 +228 的三个独立乐器表，按源顺序保存 Auth3D UID。
  /// 当前 Steam 文本库没有非空记录。不得以 pv_item 或 hand_item 填充。
  std::array<std::vector<int>, 3> instrument_auth;
  /// 难度组和表中下标共同确定一条记录。同一 edition 可出现多次，不能用它代替下标。
  std::string difficulty;
  int slot{};
  int edition{-1};  ///< 未声明的版号为 -1，与 version 无关。
};

/// pv_db 中的一条发链准备记录。frame 是动作局部帧号，缺失或无效时为 -1。
/// motion 与 stage 保留表中的标识符。记录不含节点状态，也不表示必然发生恢复。
struct OsageInit {
  std::string motion, stage;
  int frame{-1};
};

/// 合并 pv_db 与 pv_field 后的曲目。场次编号来自 DSC，可重复且不保证连续。
struct Song {
  int id = 0, bpm = 0;
  int edit = 0;  ///< 原始 pv_db.edit。模式 2 使用米制编辑坐标。
  double preview_start = 0, preview_length = 0;
  float npr_lightness = 1;
  bool
      tutorial{};  ///< 原始 pv_db 的教学标记，决定画廊入口、结算标签及是否参与排名。
  bool
      mod_definition{};  ///< 当前完整 PV 定义来自模组表，不以曲号或谱面文件位置推断。
  bool slide{};   ///< difficulty.attribute.slide 对本曲所有可用谱面生效。
  bool old_pv{};  ///< is_old_pv 选择角色专有限角，与曲号和演出风格无关。
  EyeAdjustment eye_adjustment = EyeAdjustment::kDirection;
  std::string title, english, artist, lyrics, arranger, movie_surface;
  std::string reading;         ///< 当前语言组的读音，供选曲排序和分组使用。
  std::string search_aliases;  ///< 保留另一语言组的标题、读音及作者用于搜索。
  SlotNames vocal_names,
      alternate_names;  ///< 对应原始音轨槽，不能按可用文件重新编号。
  std::filesystem::path audio_path, movie_path, effect_sound;
  std::filesystem::path
      second_movie_path;  ///< 显式 movie_list.1.name，不能借用槽零填空。
  std::array<std::string, 6> frame_textures;
  std::vector<Chart> charts;
  SlotNames cast, fields, verses, stage_lighting, hand_items, pv_items,
      vocal_characters, effect_sound_names;
  SlotNames performer_types, performer_sizes, parameter_stages, wind_files,
      collision_files;
  std::map<int, int> costumes, pseudo_same_ids, collision_ids,
      stage_light_frames;
  std::map<int, OsageInit>
      osage_init;  ///< 保留 osage_init 的原始表序号，允许同帧包含多条动作。
  std::map<int, int>
      edit_effects;  // EDIT_EFFECT 的谱面索引 → AET_GAM_EFF 文件号。
  std::set<int> edit_effect_low;  // 按谱面索引标记，不能用文件号代替。
  std::map<int, std::filesystem::path> vocal_files, alternate_files;
  std::map<int, SlotNames> parts, field_auth;
  std::map<int, std::map<int, int>> field_auth_frames;
  TableRow direct, display, chreff, camera_overrides;
  std::set<std::string> stages, motions, effects;
  FieldTable field_data;
  int field_length{-1};  ///< 当前场表最高索引。表内空槽与表外引用有不同语义。

  /// 选择存在的谱面，依次优先 EXTREME、NORMAL、首个可用项。无谱面返回空指针。
  const Chart* Choose() const;
  /// 按难度组和版号选择最低下标，未定义或该槽缺少脚本时返回空指针。
  const Chart* Choose(std::string_view difficulty, int edition) const;
  /// 依据该难度实际采用的场表检查 ex_stage 和 ex_auth_3d，忽略空槽与表外数据。
  bool HasAlternateVideo(const Chart& chart) const;
  /// 在独立副本中选择场表及可选的替代场景。谱面、演员和歌曲身份不变。
  Song ForChart(const Chart& chart, bool alternate_video = false) const;
  /// 将演出位置和动作槽解析成动作名，主角优先使用谱面覆盖。
  std::string Motion(int performer, int slot,
                     const Chart* chart = nullptr) const;
  /// 按动作 ID 优先、场次次之查碰撞配置，未配置时返回空串。
  std::string CollisionFile(int field, int motion_id) const;
  /// 显式预演舞台可能没有对应的 DSC 场次。只返回校验过文件名的碰撞配置。
  std::string StageCollisionFile(std::string_view stage) const;
  /// 判断是否无需三维角色演出，包括使用占位舞台的纯视频曲目。
  bool MusicOnly() const;

  /// 当前曲表至少装配了一个视频文件。允许槽零为空而槽一有效。
  bool HasMovie() const {
    return !movie_path.empty() || !second_movie_path.empty();
  }

  /// 结合原始视频文件、显示指令及曲目类型决定本帧合成路径。
  VideoLayer GetVideoLayer(int display) const;
  /// 本场有显式背景精灵且未指定三维舞台。缺包与正常换入精灵场必须区分。
  bool SpriteBackdrop(int field) const;
  /// 判断是否由二维图层独立演出且没有视频文件。
  bool AnimationOnly() const;

 private:
  friend struct Rom;
  /// 只读取已经胜出的同一条 PV 定义，避免跨包拼接文字或歌词。
  void SelectText(const TableRow& fields, std::string_view language);
  FieldTable base_fields_;
  int base_field_length_{-1};
  SlotNames field_collisions_, motion_collisions_;
  /// 按难度选择整张场表，重建动画、灯光和碰撞索引。
  void ResolveFields(const Chart* chart);
};

/// 曲目预检结果。文件按路径去重，缺失的可选资源记录在 warnings。
struct Bundle {
  int stage_refs = 0, resolved_stages = 0, object_sets = 0;
  std::vector<std::filesystem::path> files;
  std::vector<std::string> warnings;
  std::uint64_t bytes_read = 0;
};

/// stage_data.bin 的舞台记录，物件集 ID、纹理 ID 和动画 UID 各自独立。
struct Stage {
  /// stage_data.bin 的基础碰撞区域，矩形位于世界 XZ 平面，单位均为米。
  /// -1000 是资源定义的无地面高度。独立的 coli 文件可覆盖整组数据。
  struct Ring {
    float x{}, z{}, width{}, height{}, inside = -1000, outside = -1000;
  };

  int object_id = -1;
  std::string effect;
  int reflect_object = -1;
  bool has_reflect = false;
  bool stage_only_reflection =
      false;  ///< 有反射配置且只绘制舞台代理，角色不进入镜面通道。
  std::array<int, 3> lens{};
  int monitor_texture_id =
      -1;  // +0x38 指向抗锯齿后的舞台回放，不依赖 PV 的 frame_texture。
  int movie_texture_id =
      -1;  // stage_data 条目 +0x3C，原始纹理 ID，负值表示无视频目标。
  std::vector<int> auth_ids;
  int row_index =
      -1;  ///< stage_data.bin 原始行号，供同动作同帧的预演候选排序。
  Ring ring;
};

/// 物件库给出的归档文件名和归档内的物件、纹理成员名。
struct ObjectSet {
  int id = -1;
  std::string name, archive, obj, tex;
};

/// 动作在动作组中的位置、动作组长度与可选的全局动作 ID。
struct MotionEntry {
  std::string set;
  int index = 0, count = 0, id = -1;
};

/// Auth3D 的有效条目。category 指向归档，name 指向归档内的动画。
struct AuthEntry {
  int uid = -1;
  std::string name, category;
};

/// 禁用独立 DLC 时从可播放曲库中移除的声明。记录第一个失败阶段的各项缺件原因。
struct FilteredSong {
  int id{};
  std::string title;
  bool missing_audio{}, missing_chart{}, missing_movie{};
  bool missing_motion{}, missing_stage{}, missing_backdrop{};
};

/// 一次 ROM 挂载，持有全部索引。查询返回的指针仅在挂载未修改且仍存活时有效。
struct Rom {
  std::filesystem::path root;
  std::vector<Song> songs;
  int stage_count = 0;
  std::vector<std::string> warnings;
  std::vector<FilteredSong> filtered_songs;

  /// 接收 rom 目录或其父目录，加载主表并按顺序叠加补丁、DLC 索引。
  static Rom Open(const std::filesystem::path& path);
  /// 可选 CPK 和模组。source 为磁盘目录，root 仅用于本次资源查询。
  static Rom Open(const std::filesystem::path& path,
                  const AssetOptions& options);
#ifndef _WIN32
  /// 文档描述符挂载没有磁盘目录，source 留空。
  static Rom Open(std::shared_ptr<const CpkFiles> files,
                  const AssetOptions& options);
#endif
  std::filesystem::path source;
  std::shared_ptr<AssetMount> mount;
  /// 按 PV 编号查曲目，找不到时返回空指针。
  const Song* Find(int id) const;
  /// 校验各路径分量并相对挂载根定位资源。拒绝上级目录和链接重定向。
  std::filesystem::path Local(std::string_view relative) const;
  /// 按不区分 ASCII 大小写的舞台名查表，包括已验证的别名。
  const Stage* FindStage(std::string_view name) const;
  /// 按物件库 ID 查物件集。
  const ObjectSet* FindObjectSet(int id) const;
  /// 按物件集名称查物件集。
  const ObjectSet* FindObjectSet(std::string_view name) const;
  /// 按物件 UID 查所属物件集，用于加载跨舞台引用。
  const ObjectSet* Owner(std::string_view name) const;
  /// 按同一 UID 取集合内的物件编号。零有效，缺少所属集合或编号为 0xffff 时返回空。
  std::optional<std::uint16_t> ObjectId(std::string_view uid) const;
  /// 按完整动作名查库，未收录的动作返回空指针。
  const MotionEntry* Motion(std::string_view name) const;
  /// 用全局动作 ID 反查合并后的名称。返回值与挂载同寿命，空串表示未收录。
  std::string_view MotionName(int id) const;
  /// 先按完整动画名匹配。只有灯光编号去前导零后唯一时才允许这种别名。
  const AuthEntry* Auth(std::string_view name) const;
  /// 按原始动画 UID 查活动条目。
  const AuthEntry* Auth(int uid) const;
  /// 按完整类别名查询已合并的有效 UID，保持数值顺序。返回视图由本次挂载持有。
  std::span<const int> AuthCategory(std::string_view category) const;
  /// 经舞台记录及物件库定位现有舞台归档，缺包返回空路径。
  std::filesystem::path StagePath(std::string_view name) const;
  /// 定位可用动作组归档或二进制文件，缺组返回空路径。
  std::filesystem::path MotionPath(std::string_view name) const;
  /// 预检当前曲目关联文件和文件头，保留未解析引用供排查。
  Bundle Prepare(const Song& song) const;

 private:
  std::map<std::string, Stage> stages_;
  std::map<int, ObjectSet> objects_;

  struct ObjectKey {
    std::uint16_t set, id;
  };

  std::map<std::string, ObjectKey> owners_;
  std::map<std::string, int> object_names_, auth_names_, light_numbers_;
  std::map<std::string, MotionEntry> motions_;
  std::map<int, std::string> motion_names_;
  std::map<int, AuthEntry> clips_;
  std::map<std::string, std::vector<int>, std::less<>> auth_categories_;

  /// 各种资源来源经挂载后使用同一份曲库索引和 DLC 过滤逻辑。
  void BuildIndexes(const AssetOptions& options, bool packed);
  /// 合并曲目表，建立默认谱面、角色和场次映射。
  void IndexSongs(std::string_view language, bool filter_unplayable);
  /// 读取单个舞台表，完整校验后再合并记录。
  void IndexStages(const std::filesystem::path& path);
  /// 建立单个物件库的名称索引和物件归属关系。
  void IndexObjects(const std::filesystem::path& path);
  /// 读取动作库归档，保存动作名称到组内位置的映射。
  void IndexMotions(const std::filesystem::path& path);
  /// 仅接收有效动画，优先使用 DLC 表记录的原始 UID。
  void IndexAuth(const std::filesystem::path& path);
  /// 按物件库及实际归档补充缺少舞台表条目的已验证别名。
  void ResolveAliases();
};

/// 按末页颗粒位置和 Vorbis 采样率求秒数，文件无效时返回零。
double OggDuration(const std::filesystem::path& path);
/// 先返回本体、补丁及 DLC，再追加各模组的同名表。冲突规则由表的读取器决定。
std::vector<std::filesystem::path> TablePaths(const Rom& rom,
                                              std::string_view relative);

}  // namespace anydiva

#endif  // ANYDIVA_SRC_RESOURCES_ROM_H_
