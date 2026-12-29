#include "gameplay/scores.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <limits>
#include <stdexcept>
#include <string_view>
#include <utility>

#include "gameplay/rhythm.h"
#include "resources/rom.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <io.h>
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace anydiva {
namespace {
namespace fs = std::filesystem;
using std::runtime_error;
using std::string;
using std::string_view;
using Records = std::map<string, Best>;
constexpr const char* kLevels[]{"EASY",    "NORMAL",     "HARD",
                                "EXTREME", "EX EXTREME", "ENCORE"};

// 沿用 C# 的 PV{编号:000}-{难度索引}，EXTREME 和 EX EXTREME 分别存为 3、4。
string Key(int pv, int level) {
  string id = std::to_string(pv);
  if (id.size() < 3)
    id.insert(0, 3 - id.size(), '0');
  return "PV" + id + "-" + std::to_string(level);
}

// 限制单次读写的 JSON 字节数，超限文件由调用方保留。
constexpr auto kMaxBytes = 8 * 1024 * 1024;

// 同时验证磁盘原始字节和即将写入的评级，拒绝截断、过长编码与代理码位。
void ValidateUtf8(string_view text) {
  for (size_t i = 0; i < text.size();) {
    unsigned char c = text[i++];
    if (c < 128)
      continue;
    if (c < 0xc2 || c > 0xf4)
      throw runtime_error("Invalid UTF-8 in score file");
    unsigned count = c < 0xe0 ? 1 : c < 0xf0 ? 2 : 3;
    unsigned code = c & (0x3f >> count);
    for (unsigned n = 0; n < count; ++n) {
      if (i == text.size() || (text[i] & 0xc0) != 0x80)
        throw runtime_error("Invalid UTF-8 in score file");
      code = (code << 6) | (text[i++] & 0x3f);
    }
    if ((count == 2 && code < 0x800) || (count == 3 && code < 0x10000) ||
        (code >= 0xd800 && code <= 0xdfff) || code > 0x10ffff)
      throw runtime_error("Invalid Unicode character in score file");
  }
}

// 严格读取原格式。重复或未知字段均视为不可安全改写，避免另存时丢掉新版本字段。
struct Reader {
  string_view text;
  size_t pos = 0;

  [[noreturn]] void Invalid() const {
    throw runtime_error("Invalid rhythm-scores.json at byte " +
                        std::to_string(pos));
  }

  char Peek() const { return pos < text.size() ? text[pos] : '\0'; }

  void Space() {
    while (Peek() == ' ' || Peek() == '\t' || Peek() == '\r' || Peek() == '\n')
      ++pos;
  }

  bool Consume(char c) {
    Space();
    if (Peek() != c)
      return false;
    ++pos;
    return true;
  }

  void Need(char c) {
    if (!Consume(c))
      Invalid();
  }

  unsigned Hex() {
    unsigned code = 0;
    if (text.size() - pos < 4)
      Invalid();
    auto end = text.data() + pos + 4;
    auto parsed = std::from_chars(end - 4, end, code, 16);
    if (parsed.ec != std::errc{} || parsed.ptr != end)
      Invalid();
    pos += 4;
    return code;
  }

  // 对转义形式的 UTF-16 代理对，先合并为完整码点再编码为 UTF-8。
  void Unicode(string& value) {
    unsigned u = Hex();
    if (u >= 0xd800 && u <= 0xdbff) {
      if (text.substr(pos, 2) != "\\u")
        Invalid();
      pos += 2;
      unsigned v = Hex();
      if (v < 0xdc00 || v > 0xdfff)
        Invalid();
      u = 0x10000 + ((u - 0xd800) << 10) + v - 0xdc00;
    } else if (u >= 0xdc00 && u <= 0xdfff)
      Invalid();
    if (u < 128)
      value += char(u);
    else {
      if (u < 0x800)
        value += char(0xc0 | (u >> 6));
      else {
        if (u < 0x10000)
          value += char(0xe0 | (u >> 12));
        else {
          value += char(0xf0 | (u >> 18));
          value += char(0x80 | ((u >> 12) & 63));
        }
        value += char(0x80 | ((u >> 6) & 63));
      }
      value += char(0x80 | (u & 63));
    }
  }

  string Quoted() {
    Need('"');
    string out;
    while (Peek() != '"') {
      if (static_cast<unsigned char>(Peek()) < 32)
        Invalid();
      char c = text[pos++];
      if (c != '\\') {
        out += c;
        continue;
      }
      if (pos == text.size())
        Invalid();
      c = text[pos++];
      if (c == 'u')
        Unicode(out);
      else {
        constexpr string_view codes = "\"\\/bfnrt";
        auto i = codes.find(c);
        if (i == codes.npos)
          Invalid();
        out += "\"\\/\b\f\n\r\t"[i];
      }
    }
    ++pos;
    return out;
  }

  bool Digit() const { return Peek() >= '0' && Peek() <= '9'; }

  void Digits() {
    if (!Digit())
      Invalid();
    while (Digit())
      ++pos;
  }

  // 先界定 JSON 数字范围，再用无区域设置的转换拒绝整数溢出与非有限值。
  template <class T>
  T Number() {
    Space();
    auto begin = text.data() + pos;
    if (Peek() == '-')
      ++pos;
    if (Peek() == '0')
      ++pos;
    else
      Digits();
    if (Peek() == '.') {
      ++pos;
      Digits();
    }
    if (Peek() == 'e' || Peek() == 'E') {
      ++pos;
      if (Peek() == '+' || Peek() == '-')
        ++pos;
      Digits();
    }
    T result;
    const auto end = text.data() + pos;
    auto parsed = std::from_chars(begin, end, result);
    if (parsed.ec != std::errc{} || parsed.ptr != end || !std::isfinite(result))
      Invalid();
    return result;
  }

  Best FindBest() {
    Need('{');
    Best record;
    unsigned seen = 0;
    do {
      auto name = Quoted();
      Need(':');
      if (name == "Score" && !(seen & 1)) {
        record.score = Number<int>();
        seen |= 1;
      } else if (name == "Accuracy" && !(seen & 2)) {
        record.accuracy = Number<double>();
        seen |= 2;
      } else if (name == "Grade" && !(seen & 4)) {
        record.grade = Quoted();
        seen |= 4;
      } else if (name == "GradeFlags" && !(seen & 8)) {
        record.grade_flags = Number<unsigned>();
        if (record.grade_flags & ~0x3eu)
          Invalid();
        seen |= 8;
      } else
        Invalid();
    } while (Consume(','));
    Need('}');
    if ((seen & 7) != 7)
      Invalid();
    const int grade = RankGrade(record.grade);
    const unsigned flag = grade > 0 ? 1u << grade : 0;
    if ((seen & 8) && (!flag || !(record.grade_flags & flag) ||
                       record.grade_flags >= 2 * flag))
      Invalid();
    record.grade_flags |= flag;
    return record;
  }

  Records Parse() {
    ValidateUtf8(text);
    if (text.starts_with("\xef\xbb\xbf"))
      pos = 3;
    Records records;
    Need('{');
    if (!Consume('}')) {
      do {
        auto name = Quoted();
        Need(':');
        if (!records.emplace(name, FindBest()).second)
          Invalid();
      } while (Consume(','));
      Need('}');
    }
    Space();
    if (pos != text.size())
      Invalid();
    return records;
  }
};

string Quote(string_view value) {
  constexpr char hex[] = "0123456789abcdef";
  string out = "\"";
  for (unsigned char c : value) {
    if (c < 32) {
      out += "\\u00";
      out += hex[c >> 4];
      out += hex[c & 15];
    } else {
      if (c == '"' || c == '\\')
        out += '\\';
      out += char(c);
    }
  }
  return out + '"';
}

// to_chars 保留 double 往返精度，不把画廊显示用的两位小数写回磁盘。
string Encode(const Records& records) {
  string json = "{";
  for (const auto& [id, record] : records) {
    if (json.size() > 1)
      json += ',';
    json += Quote(id) + ":{\"Score\":" + std::to_string(record.score) +
            ",\"Accuracy\":";
    char value[64];
    auto result = std::to_chars(value, value + sizeof(value), record.accuracy);
    if (result.ec != std::errc{})
      throw runtime_error("Cannot serialize accuracy");
    json.append(value, result.ptr);
    json += ",\"Grade\":" + Quote(record.grade);
    // 单档可由 Grade 完整推回，沿用三字段格式。多档才保存额外位图。
    if (record.grade_flags & (record.grade_flags - 1))
      json += ",\"GradeFlags\":" + std::to_string(record.grade_flags);
    json += '}';
  }
  json += '}';
  if (json.size() > kMaxBytes)
    throw runtime_error("Score file too large");
  return json;
}

// 仅路径确实不存在时返回空表。其他读取错误中止本次更新，禁止覆盖旧成绩。
Records ReadFile(const fs::path& file) {
  if (file.empty())
    throw runtime_error("Empty score file path");
  const auto status = fs::symlink_status(file);
  if (status.type() == fs::file_type::not_found)
    return {};
  if (!fs::is_regular_file(status))
    throw runtime_error("Score path is not a regular file");
  std::ifstream input(file, std::ios::binary | std::ios::ate);
  const std::streamoff size = input.tellg();
  if (size < 0 || size > kMaxBytes)
    throw runtime_error("Cannot read score file or file too large");
  string text(static_cast<size_t>(size), '\0');
  if (!input.seekg(0).read(text.data(), size))
    throw runtime_error("Incomplete score file");
  return Reader{text}.Parse();
}

// 以独占创建的 .tmp 串行化本程序的写入者。创建失败时构造中止，绝不删除别人的临时文件。
struct PendingFile {
  fs::path path;
  std::FILE* stream;
  bool committed = false;

  explicit PendingFile(fs::path destination) : path(std::move(destination)) {
    path += ".tmp";
#ifdef _WIN32
    stream = _wfopen(path.c_str(), L"wbx");
#else
    stream = std::fopen(path.c_str(), "wbx");
#endif
    if (!stream)
      throw runtime_error(
          "Cannot create score file, check write access or an existing .tmp file");
  }

  PendingFile(const PendingFile&) = delete;
  PendingFile& operator=(const PendingFile&) = delete;

  ~PendingFile() {
    if (stream)
      std::fclose(stream);
    std::error_code ignored;
    if (!committed)
      fs::remove(path, ignored);
  }

  // 先刷新用户态缓冲及系统文件，再关闭句柄。任一步失败都由析构函数移除本次临时文件。
  void WriteAndClose(const string& bytes) {
    if (std::fwrite(bytes.data(), 1, bytes.size(), stream) != bytes.size() ||
        std::fflush(stream) != 0)
      throw runtime_error("Cannot write scores");
#ifdef _WIN32
    if (_commit(_fileno(stream)) != 0)
      throw runtime_error("Cannot flush scores");
#else
    if (fsync(fileno(stream)) != 0)
      throw runtime_error("Cannot flush scores");
#endif
    int rc = std::fclose(stream);
    stream = nullptr;
    if (rc != 0)
      throw runtime_error("Cannot close score file");
  }

  // 目标被占用时替换可能失败，只有系统确认成功后才解除临时文件清理责任。
  void Commit(const fs::path& file, const string& bytes) {
    WriteAndClose(bytes);
#ifdef _WIN32
    if (!MoveFileExW(path.c_str(), file.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
      throw runtime_error("Cannot replace score file, Windows error " +
                          std::to_string(GetLastError()));
#else
    fs::rename(path, file);
#endif
    committed = true;
  }
};

// 同分比较另一项未截断数值。两项全同则稳定排序保留曲库和难度顺序。
void RankScores(std::vector<ScoreRow>& rows, ScoreView view) {
  if (view != ScoreView::kByScore && view != ScoreView::kByAccuracy)
    return;
  std::stable_sort(rows.begin(), rows.end(),
                   [view](const ScoreRow& a, const ScoreRow& b) {
                     if (view == ScoreView::kByAccuracy &&
                         a.best.accuracy != b.best.accuracy)
                       return a.best.accuracy > b.best.accuracy;
                     if (a.best.score != b.best.score)
                       return a.best.score > b.best.score;
                     return a.best.accuracy > b.best.accuracy;
                   });
}

// 旧接口仍只接受破纪录的原始分。正式演奏则按 24BA7A 分开比较原始分、
// 达成率和评级标记，避免低分但评级更高的一局丢失经验。
bool Merge(Best& current, const Best& played, bool history) {
  const int grade = RankGrade(played.grade);
  if (!history) {
    if (played.score <= current.score)
      return false;
    // 旧接口只有三字段。外部传入的位图不可信，已有的评级历史也不能被
    // 一次高分低评级覆盖。未知的旧版自由文本仍可按原有格式读写。
    if (!current.grade_flags || grade < 1) {
      current = played;
      current.grade_flags = grade > 0 ? 1u << grade : 0;
      return true;
    }
  }
  if (grade < 1)
    return false;
  const unsigned flag = 1u << grade;
  if (played.score <= current.score && played.accuracy <= current.accuracy &&
      (current.grade_flags & flag))
    return false;
  current.score = std::max(current.score, played.score);
  current.accuracy = std::max(current.accuracy, played.accuracy);
  if (grade > RankGrade(current.grade))
    current.grade = played.grade;
  current.grade_flags |= flag;
  return true;
}
}  // namespace

Scores::Scores(const fs::path& file) : path_(file) {
  try {
    entries_ = ReadFile(path_);
    readable_ = true;
  } catch (const std::exception& ex) {
    error = ex.what();
  }
}

const Best* Scores::Get(int pv, int level) const {
  auto found = entries_.find(Key(pv, level));
  return found == entries_.end() || found->second.grade.empty()
             ? nullptr
             : &found->second;
}

std::vector<ScoreRow> Scores::List(const std::vector<Song>& songs,
                                   ScoreView view) const {
  std::vector<ScoreRow> rows;
  for (const auto& song : songs) {
    if (song.tutorial)
      continue;
    for (int n = 0; n < int(std::size(kLevels)); ++n) {
      if (std::none_of(song.charts.begin(), song.charts.end(),
                       [n](const Chart& c) {
                         return c.exists && c.label == kLevels[n];
                       }))
        continue;
      auto best = Get(song.id, n);
      if (!best && view != ScoreView::kAll)
        continue;
      rows.push_back(
          {song.id, n, song.title, kLevels[n], best ? *best : Best{}});
    }
  }
  RankScores(rows, view);
  return rows;
}

Scores::Scores(const fs::path& file, const Rom& rom) : Scores(file) {
  if (!readable_)
    return;
  table_ = RankTable::Load(rom.root);
  for (const auto& song : rom.songs) {
    if (song.tutorial)
      continue;
    for (const auto& chart : song.charts) {
      if (!chart.exists)
        continue;
      for (int d = 0; d < int(std::size(kLevels)); ++d)
        if (chart.label == kLevels[d])
          charts_.emplace(Key(song.id, d), d);
    }
  }
  rank_ = CalculateRank(entries_);
}

PlayerRank Scores::CalculateRank(const Records& records) const {
  if (!table_.At(0).available)
    return {};
  // 645380 内的重复结算规则尚未确认。暂用本机策略，每个谱面只贡献最高
  // 评级的权重，追加版有独立的键。重算可以导入旧三字段记录且不重复发放。
  int points = 0;
  for (const auto& [id, best] : records) {
    const auto found = charts_.find(id);
    if (found == charts_.end() || best.score <= 0)
      continue;
    const int value = table_.Points(found->second, RankGrade(best.grade));
    points += std::min(value, std::numeric_limits<int>::max() - points);
  }
  return table_.At(points);
}

std::optional<int> Scores::VpAward(int level, const RhythmGame& game) const {
  if (const auto key = game.VpGrade())
    return table_.Vp(level, *key, game.no_fail);
  return std::nullopt;
}

ScoreUpdate Scores::Submit(int pv, int level, const RhythmGame& game,
                           int modifier) {
  if (readable_)
    error.clear();
  ScoreUpdate out{{rank_, rank_}};
  if (!game.finished || game.practice || game.no_fail ||
      game.chart.groups.empty() || modifier != 0 || !game.Cleared() ||
      !charts_.contains(Key(pv, level)))
    return out;
  out.new_score = Commit(
      pv, level, {game.ResultScore().total, game.Accuracy(), game.Grade()},
      &out.rank);
  return out;
}

bool Scores::Save(int pv, int level, Best best) {
  return Commit(pv, level, std::move(best), nullptr);
}

bool Scores::Commit(int pv, int level, Best best, RankChange* rank) {
  if (!readable_)
    return false;
  error.clear();
  try {
    if (pv < 0 || level < 0 || level >= int(std::size(kLevels)) ||
        !std::isfinite(best.accuracy) || best.accuracy < 0)
      throw runtime_error("Invalid score");
    if (best.score <= 0)
      return false;
    if (best.grade.empty())
      throw runtime_error("Missing score grade");
    ValidateUtf8(best.grade);
    const auto id = Key(pv, level);
    auto latest = ReadFile(path_);
    const auto entry = [&](const Records& records) {
      const auto found = records.find(id);
      return found == records.end() ? Best{} : found->second;
    };
    // 未产生变化时不要求写权限。写入者必须在持有独占临时文件后重读，
    // 从同一份记录求变更前后的等级，避免把别的进程刚保存的经验算成本次奖励。
    auto candidate = entry(latest);
    bool new_score = false;
    PlayerRank previous = CalculateRank(latest);
    if (Merge(candidate, best, rank != nullptr)) {
      if (!path_.parent_path().empty())
        fs::create_directories(path_.parent_path());
      PendingFile temp(path_);
      latest = ReadFile(path_);
      previous = CalculateRank(latest);
      candidate = entry(latest);
      new_score = best.score > candidate.score;
      if (Merge(candidate, best, rank != nullptr)) {
        latest[id] = std::move(candidate);
        temp.Commit(path_, Encode(latest));
      }
    }
    rank_ = CalculateRank(latest);
    entries_.swap(latest);
    if (rank)
      *rank = {previous, rank_};
    return new_score;
  } catch (const std::exception& ex) {
    error = ex.what();
    return false;
  }
}
}  // namespace anydiva
