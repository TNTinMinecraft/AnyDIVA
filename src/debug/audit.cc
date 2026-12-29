#include "debug/audit.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <locale>
#include <sstream>
#include <stdexcept>

#include "effects/effects.h"
#include "gameplay/rhythm.h"
#include "resources/rom.h"
#include "scene/scene.h"
#include "sprites/titles.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <wincrypt.h>
#endif

#include "resources/asset_io.h"

namespace anydiva {
namespace {
namespace fs = std::filesystem;
using std::string;
using std::string_view;

string PvName(int id) {
  auto name = std::to_string(id);
  if (name.size() < 3)
    name.insert(0, 3 - name.size(), '0');
  return name;
}

string Utf8(const fs::path& path) {
  auto bytes = path.generic_u8string();
  return {bytes.begin(), bytes.end()};
}

string Quote(string_view value) {
  string out = "\"";
  for (char c : value) {
    if (c == '"')
      out += '"';
    out += c == '\r' || c == '\n' ? ' ' : c;
  }
  out += '"';
  return out;
}

void Require(bool condition, string_view message) {
  if (!condition)
    throw std::runtime_error(string(message));
}

// 创建结果表并固定数字区域设置，避免小数点随系统语言改变。
std::ofstream Report(const fs::path& path, string_view header,
                     bool bom = true) {
  std::ofstream out(path);
  Require(out.is_open(), "Cannot create " + Utf8(path));
  out.exceptions(std::ios::failbit | std::ios::badbit);
  out.imbue(std::locale::classic());
  if (bom)
    out << "\xef\xbb\xbf";
  out << header << '\n';
  return out;
}

// 可选基准表的前几列均为 ASCII，仅读取所需列，跳过 projected_ns 后带引号的元组。
using Row = std::vector<string>;
using Table = std::map<string, std::vector<Row>>;

Table Reference(const fs::path& file, int columns) {
  Table table;
  if (!fs::exists(file))
    return table;
  std::ifstream input(file);
  string line;
  Require(bool(std::getline(input, line)), "Cannot read " + Utf8(file));
  while (std::getline(input, line)) {
    if (line.ends_with('\r'))
      line.pop_back();
    if (line.empty())
      continue;
    std::istringstream row(line);
    Row cells(columns);
    for (auto& cell : cells)
      Require(bool(std::getline(row, cell, ',')),
              "Incomplete row in " + Utf8(file));
    table[cells.front()].push_back(std::move(cells));
  }
  Require(!table.empty(), "No rows in " + Utf8(file));
  return table;
}

#ifdef _WIN32
// 使用系统接口分别校验原始字节和解码命令流，后者还能发现参数宽度变化。
string Sha256(string_view data) {
  struct Context {
    HCRYPTPROV provider{};
    HCRYPTHASH hash{};

    ~Context() {
      if (hash)
        CryptDestroyHash(hash);
      if (provider)
        CryptReleaseContext(provider, 0);
    }
  } ctx;

  BYTE bytes[32];
  DWORD length = sizeof bytes;
  Require(
      CryptAcquireContextW(&ctx.provider, nullptr, nullptr, PROV_RSA_AES,
                           CRYPT_VERIFYCONTEXT) &&
          CryptCreateHash(ctx.provider, CALG_SHA_256, 0, 0, &ctx.hash) &&
          CryptHashData(ctx.hash, reinterpret_cast<const BYTE*>(data.data()),
                        static_cast<DWORD>(data.size()), 0) &&
          CryptGetHashParam(ctx.hash, HP_HASHVAL, bytes, &length, 0) &&
          length == sizeof bytes,
      "System SHA-256 failed");
  constexpr char hex[] = "0123456789abcdef";
  string result;
  for (auto b : bytes) {
    result += hex[b >> 4];
    result += hex[b & 15];
  }
  return result;
}

string EventDigest(const DscScript& script) {
  string json = "[";
  json.reserve(script.commands.size() * 40);
  auto number = [&](int value) {
    char buffer[16];
    auto [end, ec] = std::to_chars(buffer, buffer + sizeof buffer, value);
    if (ec != std::errc{})
      throw std::runtime_error("Invalid event value");
    json.append(buffer, end);
  };
  for (auto& c : script.commands) {
    if (json.size() > 1)
      json += ',';
    json += '[';
    number(c.offset);
    json += ',';
    if (c.tick)
      number(*c.tick);
    else
      json += "null";
    json += ',';
    number(c.branch);
    json += ',';
    number(c.op);
    for (int a : script.Args(c)) {
      json += ',';
      number(a);
    }
    json += ']';
  }
  json += ']';
  return Sha256(json);
}
#endif

// 分别核对事件前一个时间单位和事件当下的游标，覆盖同帧多指令及分支边界。
void VerifyCursor(const DscScript& script, int branch) {
  int last = -1;
  const auto& commands = script.commands;
  for (std::size_t i = 0; i < commands.size();) {
    auto tick = commands[i].tick;
    int previous = last;
    do {
      if (commands[i].Enabled(branch))
        last = static_cast<int>(i);
      ++i;
    } while (i < commands.size() && commands[i].tick == tick);
    if (!tick)
      continue;
    double relative = double(*tick) - script.MusicTick(branch);
    if (script.LastAt(relative / 100000, branch) != last ||
        script.LastAt((relative - 1) / 100000, branch) != previous)
      throw std::runtime_error("DSC cursor at tick " + std::to_string(*tick));
  }
}

// 原始脚本的命令、分支、目标数量及可选的基准摘要。
struct ScriptStats {
  int count{}, times{}, common{}, normal{}, success{}, fields{}, targets{},
      groups{};
  string file_hash, event_hash;

  void Scan(const DscScript& script, const fs::path& file) {
    count = static_cast<int>(script.commands.size());
    bool in_group = false;
    for (const auto& c : script.commands) {
      if (!c.Control()) {
        if (c.branch == 1)
          ++normal;
        else if (c.branch == 2)
          ++success;
        else
          ++common;
      }
      switch (c.op) {
        case 1:
          ++times;
          in_group = false;
          break;
        case 6:
          ++targets;
          if (!in_group)
            ++groups;
          in_group = true;
          break;
        case 14:
          ++fields;
          break;
      }
    }
#ifdef _WIN32
    AssetInput input(file, std::ios::binary | std::ios::ate);
    auto length = input.tellg();
    Require(length >= 4 && length <= 0x2bf20, "DSC size changed");
    string bytes(static_cast<std::size_t>(length), '\0');
    Require(bool(input.seekg(0).read(bytes.data(), length)),
            "Short read hashing DSC");
    file_hash = Sha256(bytes);
    event_hash = EventDigest(script);
#else
    (void)file;
#endif
  }

  void Verify(const Row& ref) const {
    Require(count == std::stoi(ref[3]) && times == std::stoi(ref[5]) &&
                common == std::stoi(ref[12]) && normal == std::stoi(ref[13]) &&
                success == std::stoi(ref[14]) && fields == std::stoi(ref[15]) &&
                targets == std::stoi(ref[16]),
            "Command counts differ from scripts.csv");
    if (!file_hash.empty()) {
      Require(file_hash == ref[21], "DSC SHA-256 differs");
      Require(event_hash == ref[22], "Decoded events SHA-256 differs");
    }
  }

  void Write(std::ostream& out) const {
    out << count << ',' << times << ',' << common << ',' << normal << ','
        << success << ',' << fields << ',' << targets << ',' << groups << ','
        << file_hash << ',' << event_hash;
  }
};

// 逐谱面的判定和计分回归统计，原始目标与合并后的按键组分别计数。
struct PlayStats {
  std::array<int, 14> counts{};
  int bonus{}, early{}, samples{}, combo{}, score{};
  double first{}, last{};
  string grade;

  void Scan(RhythmChart chart, int level) {
    counts[0] = chart.targets;
    counts[1] = static_cast<int>(chart.groups.size());
    if (!chart.groups.empty()) {
      first = chart.groups.front().hit;
      last = chart.groups.back().hit;
    }
    int chains = 0, combo_notes = 0, chain_points = 0, tail = 0;
    int actual_run = 0, basis_run = 0, actual_bonus = 0, basis_bonus = 0;
    double previous = -std::numeric_limits<double>::infinity();
    for (const auto& g : chart.groups) {
      if (!(g.hit > g.spawn && g.hit >= previous && std::isfinite(g.hit) &&
            std::isfinite(g.spawn)))
        throw std::runtime_error("Invalid target timing");
      previous = g.hit;
      ++counts.at(1 + g.notes.size());
      ++counts[g.from_bar ? 7 : 6];
      if (g.flags)
        ++counts[9];
      int linked = 0;
      for (const auto& n : g.notes) {
        if (n.Hold())
          ++counts[10];
        if (n.Chain())
          ++linked;
      }
      if (g.chain_head) {
        ++counts[11];
        ++chains;
      }
      if (g.continuation) {
        ++counts[12];
        chain_points += 10 * std::min(50, ++tail) + (g.chain_end ? 1000 : 0);
      } else {
        ++combo_notes;
        tail = 0;
      }
      if (g.chain_end)
        --chains;
      if (linked && std::size_t(linked) != g.notes.size())
        ++counts[13];
      if (chains < 0 || chains > 1)
        throw std::runtime_error("Unbalanced slide chain");
      // 原始 TARGET_FLAG 的最低位只排除分母中的一次 CHANCE 计数。实际全命中
      // 仍递增奖励，两个计数器到下一段才重新对齐。
      if (!g.bonus || g.begins_bonus)
        actual_run = basis_run = 0;
      if (g.bonus) {
        ++bonus;
        if (!g.PureContinuation()) {
          actual_bonus += 10 * std::min(50, ++actual_run);
          if (!(g.flags & 1))
            basis_bonus += 10 * std::min(50, ++basis_run);
        }
      }
      if (g.spawn < 0)
        ++early;
    }
    Require(!chains, "Missing slide chain end");
    auto game = RhythmGame::Replay(std::move(chart), level);
    combo = game.max_combo;
    score = game.score;
    grade = counts[1] ? game.Grade() : "empty";
    if (combo_notes) {
      Require(!game.failed && game.next == game.chart.groups.size() &&
                  grade == "PERFECT" && game.counts[0] == combo_notes &&
                  combo == combo_notes && game.combo == combo_notes &&
                  game.hold_score == 0 && game.chain_bonus == chain_points &&
                  game.bonus_score == actual_bonus &&
                  score == game.reference_score + game.life_bonus +
                               chain_points + actual_bonus - basis_bonus,
              "Ideal replay failed");
    }
  }

  void Verify(const Row& ref) const {
    for (std::size_t i = 0; i < counts.size(); ++i)
      Require(std::stoi(ref[i + 7]) == counts[i],
              "Target counts differ from charts.csv");
  }

  void VerifySamples(const RhythmChart& chart, int origin,
                     const std::vector<Row>& rows) {
    Require(rows.size() == chart.groups.size(), "Incomplete timing samples");
    for (const auto& row : rows) {
      const auto& g = chart.groups.at(samples++);
      string kinds;
      for (auto& note : g.notes) {
        if (!kinds.empty())
          kinds += ' ';
        kinds += std::to_string(note.kind);
      }
      // 旧样本的 28~ 是整小节近似值。按 10456FC0 先截断单精度拍长，再乘拍数；
      // 对指令 58 仍然使用样本中的精确纳秒值。
      auto flight = std::stoll(row[10]);
      auto hit = std::stoll(row[11]);
      if (row[7] == "28~") {
        const auto bpm = std::stoi(row[8]);
        const auto beats = std::stoll(row[9]) + 1;
        Require(bpm > 0 && beats > 0 && beats <= 1000000,
                "Invalid timing sample");
        const auto beat = static_cast<std::int64_t>(60.f / bpm * 1e9f);
        hit += beat * beats - flight;
        flight = beat * beats;
      }
      if (std::stoi(row[1]) != samples ||
          std::llround(g.spawn * 1e5) + origin != std::stoi(row[3]) ||
          row[4] != kinds || std::stoi(row[5]) != g.flags ||
          row[6] != (g.chain_head     ? "head"
                     : g.continuation ? "continuation"
                                      : "") ||
          row[7] != (g.from_bar ? "28~" : "58") ||
          std::llround((g.hit - g.spawn) * 1e9) != flight ||
          std::llround(g.hit * 1e9) + origin * 10000LL != hit)
        throw std::runtime_error("Timing sample differs at group " +
                                 std::to_string(samples));
    }
  }

  void Write(std::ostream& out) const {
    for (int value : counts)
      out << value << ',';
    out << bonus << ',' << early << ',';
    if (counts[1])
      out << std::fixed << std::setprecision(9) << first << ',' << last;
    else
      out << ',';
    out << ',' << samples << ',' << grade << ',' << combo << ',' << score;
  }
};

constexpr auto kDscHeader =
    "file,instructions,time_count,common,mode1,mode2,field_count,target_count,target_groups,"
    "sha256,events_sha256,reference,error";
constexpr auto kRhythmHeader =
    "file,targets,groups,single,double,triple,four,fixed_ms_groups,bar_estimated_groups,unknown_groups,"
    "flagged_groups,hold_4_7_targets,chain_head_groups,chain_continuation_groups,mixed_groups,"
    "bonus_groups,pre_audio_spawns,first_hit,last_hit,sample_groups,replay,combo,score_no_hold,reference,error";

// 逐脚本核对两个分支。可用的本地逆向基准只参与对照，不参与解码。
int ScriptAudit(const Rom& rom, const fs::path& dir, bool rhythm, int pv,
                int branch) {
  auto reference_dir = rom.root.parent_path().parent_path() / "divamegamix" /
                       (rhythm ? "gameplay" : "dsc") / "data";
  auto refs = rhythm ? Reference(reference_dir / "charts.csv", 21)
                     : Reference(reference_dir / "scripts.csv", 23);
  Table timing;
  if (rhythm)
    timing = Reference(reference_dir / "samples.csv", 12);
  const bool compare = !refs.empty();
  auto out = Report(dir / (rhythm ? "audit-rhythm.csv" : "audit-dsc.csv"),
                    rhythm ? kRhythmHeader : kDscHeader);
  std::set<fs::path> files;
  string filter = "pv_" + PvName(pv) + "_";
  for (const auto& entry : AssetFiles(rom.Local("script"))) {
    auto name = Utf8(entry.filename());
    if (name.ends_with(".dsc") && (!pv || name.starts_with(filter)))
      files.insert(rom.Local("script/" + name));
  }
  int errors = 0, matched = 0, events = 0, targets = 0, groups = 0, samples = 0,
      replays = 0;
  auto write_failure = [&](const string& name, const string& message) {
    out << Quote(name) << string(rhythm ? 24 : 11, ',') << "failed,"
        << Quote(message) << '\n';
    if (++errors <= 10)
      std::cerr << name << ": " << message << '\n';
  };
  for (auto& file : files) {
    auto name = Utf8(file.filename());
    auto ref = refs.extract(name);
    try {
      auto script = DscScript::Load(file);
      if (compare)
        Require(ref && ref.mapped().size() == 1,
                "Missing or duplicate reference row");
      string status = compare ? "match" : "unavailable";
      std::ostringstream row;
      row.imbue(std::locale::classic());
      if (rhythm) {
        int level = RhythmChart::DifficultyOf(name);
        PlayStats stats;
        auto chart = RhythmChart::Read(script, branch, level);
        if (auto it = timing.find(name); it != timing.end())
          stats.VerifySamples(chart, script.MusicTick(branch), it->second);
        stats.Scan(std::move(chart), level);
        if (script.has_alternates) {
          PlayStats other;
          other.Scan(RhythmChart::Read(script, 3 - branch, level), level);
          Require(stats.counts == other.counts,
                  "Branches differ in target counts");
        }
        if (compare)
          stats.Verify(ref.mapped().front());
        targets += stats.counts[0];
        groups += stats.counts[1];
        samples += stats.samples;
        if (stats.counts[1])
          ++replays;
        row << (name.find_first_of(",\"\r\n") == string::npos ? name
                                                              : Quote(name))
            << ',';
        stats.Write(row);
      } else {
        ScriptStats stats;
        stats.Scan(script, file);
        for (int b : {1, 2}) {
          VerifyCursor(script, b);
          auto tl = ChartTimeline::Project(script, b);
          Require(tl.routed.size() == script.commands.size(),
                  "Incomplete projected timeline");
        }
        if (compare) {
          stats.Verify(ref.mapped().front());
          if (stats.file_hash.empty())
            status = "counts match";
        }
        events += stats.count;
        targets += stats.targets;
        groups += stats.groups;
        row << Quote(name) << ',';
        stats.Write(row);
      }
      if (compare)
        ++matched;
      out << row.str() << ',' << status << (rhythm ? ",\n" : ",\"\"\n");
    } catch (const std::exception& e) {
      write_failure(name, e.what());
    }
  }
  for (const auto& [name, unused] : refs)
    if (!pv || name.starts_with(filter))
      write_failure(name, "Missing DSC in ROM");
  out.close();
  std::cout << (rhythm ? "Rhythm" : "DSC") << ": " << files.size()
            << " scripts, ";
  if (rhythm)
    std::cout << samples << " timing samples, " << replays
              << " ideal replays, ";
  else
    std::cout << events << " commands, ";
  std::cout << targets << " targets in " << groups << " groups, ";
  if (compare)
    std::cout << matched << " reference matches, ";
  else
    std::cout << "reference unavailable, ";
  std::cout << errors << " errors\n";
  return files.empty() || errors ? 1 : 0;
}

// 输出单曲预检、场次和默认谱面信息，不创建窗口。
int Probe(const Rom& rom, const Song& song, int branch) {
  int audio = 0, movies = 0;
  for (const auto& s : rom.songs) {
    if (!s.audio_path.empty())
      ++audio;
    if (!s.movie_path.empty())
      ++movies;
  }
  std::cout << "ROM: " << rom.songs.size() << " songs, " << rom.stage_count
            << " stages, " << audio << " OGG, " << movies << " movies\n"
            << "PV" << PvName(song.id) << ' ' << song.title << " / "
            << song.artist << " / " << song.bpm << " BPM / "
            << OggDuration(song.audio_path) << " s\n";
  auto bundle = rom.Prepare(song);
  std::cout << bundle.files.size() << " files, " << bundle.resolved_stages
            << '/' << bundle.stage_refs << " stages, " << bundle.object_sets
            << " object sets, " << bundle.warnings.size() << " warnings\n";
  for (const auto& warning : bundle.warnings)
    std::cout << "  " << warning << '\n';
  for (const auto& chart : song.charts)
    std::cout << "  " << chart.label << ' ' << chart.level << "  "
              << (chart.exists ? Utf8(chart.path.filename()) : "missing")
              << '\n';
  const auto* chart = song.Choose();
  if (!chart)
    return song.MusicOnly() ? 0 : 1;
  auto timeline = ChartTimeline::Load(chart->path, branch, song.edit);
  auto rhythm = RhythmChart::Read(timeline.script, branch);
  std::cout << "Branch " << branch << ", " << timeline.fields.size()
            << " fields, " << timeline.cameras.size() << " cameras, "
            << timeline.edit_cameras.size() << " edit cameras, "
            << timeline.motions.size() << " motions, " << rhythm.targets
            << " targets, " << rhythm.groups.size() << " groups\n";
  for (const auto& [id, actor] : song.cast) {
    std::cout << "  Cast " << id << ": " << actor;
    if (auto it = song.parts.find(id); it != song.parts.end()) {
      int shown = 0;
      for (const auto& [key, value] : it->second) {
        if (++shown > 3)
          break;
        std::cout << "  " << key << '=' << value;
      }
    }
    std::cout << '\n';
  }
  return 0;
}

// 按音频时钟以 60 Hz 导出世界坐标镜头，沿用演出端的切镜与末段回退规则。
int CameraTable(const Rom& rom, const Song& song, const fs::path& dir,
                int branch) {
  const auto* chart = song.Choose();
  Require(chart != nullptr, "No DSC chart");
  auto timeline = ChartTimeline::Load(chart->path, branch, song.edit);
  auto cameras = CameraTrack::Load(rom.root, song);
  auto file = dir / ("camera-" + PvName(song.id) + ".csv");
  auto out = Report(file, "time,x,y,z,tx,ty,tz,fov,roll", false);
  std::size_t next = 0;
  int frames = 0;
  for (int i = 0; i < timeline.end_time * 60; ++i) {
    double t = i / 60.;
    while (next < timeline.cameras.size() && timeline.cameras[next].time <= t)
      ++next;
    if (!next)
      continue;
    auto view = cameras.Sample(timeline, timeline.cameras[next - 1], t);
    if (!view)
      continue;
    out << std::fixed << std::setprecision(6) << t << std::defaultfloat
        << std::setprecision(std::numeric_limits<float>::max_digits10);
    for (auto v : view->eye)
      out << ',' << v;
    for (auto v : view->target)
      out << ',' << v;
    out << ',' << view->fov << ',' << view->roll << '\n';
    ++frames;
  }
  out.close();
  std::cout << Utf8(file) << ": " << frames << " camera samples\n";
  return frames ? 0 : 1;
}

// 每条缺项单列。表中声明、所选分支实际抵达的场次和运行时回退措施分别保存。
struct SceneGap {
  string kind, name, path, handling;
  std::set<int> declared, reached;
  int calls{};
  double first{}, last{};

  // 仅保存缺失项的原始名称和预期路径。路径未知时保留空串。
  SceneGap(string_view k, string n, string p)
      : kind(k), name(std::move(n)), path(std::move(p)) {}

  // 重复场次也计入调用次数，首末时间对应指令触发时刻。
  void Visit(double t) {
    if (!calls++)
      first = t;
    last = t;
  }

  // 从曲目表取声明场次，再与所选分支的实际场次序列求交。无显式场次不代表资源可省略。
  void Schedule(const Song& song, const ChartTimeline& tl) {
    if (kind == "stage") {
      for (auto& [field, key] : song.fields)
        if (key == name)
          declared.insert(field);
      handling = "keep last readable stage if available";
    } else if (kind == "auth") {
      for (auto& [field, key] : song.stage_lighting)
        if (key == name)
          declared.insert(field);
      if (!declared.empty()) {
        kind = "light";
        handling = "use stage and cut settings without missing light clip";
      } else {
        for (auto& [field, slots] : song.field_auth)
          for (auto& [slot, key] : slots)
            if (key == name)
              declared.insert(field);
        handling = "skip unbound animation";
      }
    }
    for (auto& field : tl.fields)
      if (declared.contains(field.index)) {
        Visit(field.time);
        reached.insert(field.index);
      }
    if (declared.empty())
      handling = "no explicit field binding";
    else if (!calls)
      handling = "not reached in selected chart and branch";
  }

  // 在独立 CSV 保留真实缺项。没有指令调用时留空时间列，避免误读为开场触发。
  void Write(std::ostream& out, string_view pv, const string& chart,
             int branch) const {
    auto list = [](const std::set<int>& values) {
      string result;
      for (int v : values) {
        if (!result.empty())
          result += ' ';
        result += std::to_string(v);
      }
      return result;
    };
    out << pv << ',' << Quote(chart) << ',' << branch << ',' << kind << ','
        << Quote(name) << ',' << Quote(path) << ",unresolved,"
        << Quote(list(declared)) << ',' << Quote(list(reached)) << ',' << calls
        << ',';
    if (calls)
      out << std::fixed << std::setprecision(5) << first << ',' << last;
    else
      out << ',';
    out << ',' << Quote(handling) << '\n';
  }
};

// 单曲演出统计。原始文件引用与当前分支实际使用的动作、舞台分别计数。
struct ShowStats {
  int actors{}, clips{}, missing_clips{}, stages{}, missing_stages{}, cameras{},
      missing_cameras{};
  string notes;
  TitleStats title;
  std::vector<SceneGap> gaps;

  // 先构建所选时间轴再判断可达性。纯视频或二维演出无需检查三维动作和镜头。
  void Inspect(const Rom& rom, const Song& song, const Chart* chart, int branch,
               bool loading) {
    if (!chart) {
      Require(song.MusicOnly(), "No DSC chart");
      return;
    }
    auto tl = ChartTimeline::Load(chart->path, branch, song.edit);
    std::set<string> names;
    if (loading) {
      title = Titles({}, rom, song, tl).Verify();
      for (auto& gap : gaps)
        gap.Schedule(song, tl);
      for (const auto& cue : tl.fields)
        if (auto it = song.fields.find(cue.index); it != song.fields.end())
          names.insert(it->second);
    } else if (!song.MusicOnly()) {
      for (const auto& [_, stage] : song.fields)
        names.insert(stage);
    }
    stages = static_cast<int>(names.size());
    for (const auto& stage : names)
      if (rom.StagePath(stage).empty())
        ++missing_stages;
    if (song.MusicOnly())
      return;
    CheckCameras(rom, song, tl, loading);
    CheckMotions(rom, song, chart, tl);
  }

  // 直接查原编号才算相机命中。运行时的轨迹回退另行记录，不能抵消原始缺项。
  void CheckCameras(const Rom& rom, const Song& song, const ChartTimeline& tl,
                    bool loading) {
    auto track = CameraTrack::Load(rom.root, song);
    for (const auto& c : tl.cameras) {
      ++cameras;
      if (track.Sample(c.index, c.frame))
        continue;
      ++missing_cameras;
      if (loading) {
        auto stem = "CAMPV" + PvName(song.id);
        auto part = c.index == 1 ? "_BASE"
                                 : "_PARTS" + string(c.index < 10 ? "0" : "") +
                                       std::to_string(c.index);
        auto& gap = gaps.emplace_back("camera", stem + part,
                                      "auth_3d/" + stem + ".farc");
        gap.Visit(c.time);
        gap.handling =
            track.Sample(tl, c, c.time)
                ? "continue preceding PARTS with original FOV only while BASE pose agrees, hold final key"
                : "hold preceding valid view if available";
      }
    }
    if (!loading) {
      for (const auto& c : tl.edit_cameras) {
        ++cameras;
        if (!tl.CameraAt(c.time))
          ++missing_cameras;
      }
    }
  }

  // 按演出位置去重当前分支引用的动作槽，只统计阵容包含的角色。
  void CheckMotions(const Rom& rom, const Song& song, const Chart* chart,
                    const ChartTimeline& tl) {
    for (const auto& [slot, _] : song.parts) {
      if (!song.cast.contains(slot))
        continue;
      std::set<int> ids;
      for (const auto& m : tl.motions)
        if (m.performer == slot)
          ids.insert(m.index);
      if (ids.empty() && !slot)
        ids.insert(1);
      int before = clips;
      for (int id : ids) {
        auto name = song.Motion(slot, id, chart);
        if (!name.empty() && !rom.MotionPath(name).empty())
          ++clips;
        else {
          ++missing_clips;
          if (!notes.empty())
            notes += " | ";
          notes += std::to_string(slot) + "/" + std::to_string(id) + " " + name;
        }
      }
      if (clips > before)
        ++actors;
    }
  }
};

// 两个独立报告分别保留原始文件清单及场次缺口。相机成员缺项不重复计入文件数。
struct Manifest {
  std::ofstream out, gaps;
  int refs{}, missing{};

  // 按表中完整名称查找文件。缺失舞台只查预期包名用于诊断，不改写解析结果。
  void Scan(const Rom& rom, const Song& song,
            std::vector<SceneGap>& unresolved) {
    string pv = PvName(song.id);
    auto record = [&](string_view kind, const string& name,
                      const fs::path& file) {
      bool ok = !file.empty() && AssetIsFile(file) && AssetSize(file) > 0;
      string relative =
          file.empty() ? "" : Utf8(file.lexically_relative(rom.root));
      out << pv << ',' << kind << ',' << Quote(name) << ',' << Quote(relative)
          << (ok ? ",resolved\n" : ",unresolved\n");
      ++refs;
      if (!ok) {
        ++missing;
        if (kind == "stage" || kind == "auth" || kind == "cast-object") {
          if (kind == "stage" && relative.empty()) {
            const auto* stage = rom.FindStage(name);
            auto set = stage ? rom.FindObjectSet(stage->object_id)
                             : rom.FindObjectSet(name);
            if (set)
              relative = "objset/" + set->archive;
          }
          unresolved.emplace_back(kind, name, relative);
        }
      }
    };
    for (const auto& [key, value] : song.direct)
      record("direct", key,
             key == "movie_file_name" ? song.movie_path : rom.Local(value));
    auto animations = song.effects;
    for (const auto& name : song.stages) {
      record("stage", name, rom.StagePath(name));
      if (auto stage = rom.FindStage(name)) {
        for (auto id : stage->auth_ids)
          if (auto auth = rom.Auth(id))
            animations.insert(auth->name);
      }
    }
    for (const auto& [key, name] : song.chreff) {
      if (!key.ends_with(".name"))
        continue;
      auto type = song.chreff.find(key.substr(0, key.size() - 4) + "type");
      if (type == song.chreff.end())
        continue;
      if (type->second == "AUTH3D_OBJ") {
        string set_name = name;
        std::erase(set_name, '_');
        auto set = rom.FindObjectSet(set_name);
        record("cast-object", name,
               set ? rom.Local("objset/" + set->archive) : fs::path{});
      }
      if (type->second == "AUTH3D" && name.starts_with("EFFCHRPV"))
        animations.insert(name);
    }
    for (const auto& [_, name] : song.stage_lighting)
      animations.insert(name);
    for (const auto& name : animations) {
      auto entry = rom.Auth(name);
      record("auth", name,
             entry ? rom.Local("auth_3d/" + entry->category + ".farc")
                   : fs::path{});
    }
    for (const auto& name : song.motions)
      record("motion", name, rom.MotionPath(name));
    std::set<string> sprites;
    for (const auto& [_, row] : song.field_data) {
      auto it = row.find("spr_set_back");
      if (it != row.end() && !it->second.empty())
        sprites.insert(it->second);
    }
    for (const auto& name : sprites) {
      string lower = name;
      for (auto& c : lower)
        if (c >= 'A' && c <= 'Z')
          c = static_cast<char>(c + ('a' - 'A'));
      record("sprite", name, rom.Local("2d/" + lower + ".farc"));
    }
  }
};

constexpr auto kAuditHeader =
    "pv,mode,audio,chart,performers,clips,unresolvedMotionCues,stages,missingSets,cameraMatches,cameraCues,notes";
constexpr auto kLoadingHeader =
    "pv,chart,stages,stageMisses,motionSlots,missingActiveClips,cameraCues,missingCameras,aetLayers,"
    "backgrounds,sprites,missingLayers,missingSources,failedTiles,particleBanks,soundBanks,members,bytes,"
    "missingBanks,playCues,unresolvedPlay,stopCues,unresolvedStop,sounds,issues";

// 按 kLoadingHeader 固定顺序输出。特效与动作可能同时缺失，保留两处说明。
void WriteLoading(std::ostream& out, string_view id, string_view label,
                  const ShowStats& stats, const ShowEffects& banks) {
  const auto& title = stats.title;
  string notes = stats.notes;
  if (!notes.empty() && !banks.notes.empty())
    notes += " | ";
  out << id << ',' << label << ',' << stats.stages << ','
      << stats.missing_stages << ',' << stats.clips + stats.missing_clips << ','
      << stats.missing_clips << ',' << stats.cameras << ','
      << stats.missing_cameras << ',' << title.layers << ','
      << title.backgrounds << ',' << title.sprites << ','
      << title.missing_layers << ',' << title.missing_sources << ','
      << title.failed_tiles << ',' << banks.particle_banks << ','
      << banks.sound_banks << ',' << banks.members << ',' << banks.bytes << ','
      << banks.missing << ',' << banks.play << ',' << banks.unresolved_play
      << ',' << banks.stop << ',' << banks.unresolved_stop << ','
      << banks.sounds << ',' << Quote(notes + banks.notes) << '\n';
}

// 旧版汇总表仍保留原有列序和引号规则，供历史结果逐行对比。
void WriteSummary(std::ostream& out, string_view id, string_view label,
                  const Song& song, bool audio, bool movie,
                  const ShowStats& stats) {
  string notes = stats.notes;
  string mode = "3D";
  if (song.MusicOnly()) {
    mode = movie ? "VIDEO" : song.AnimationOnly() ? "2D" : "OGG";
    notes = movie                  ? "movie present"
            : song.AnimationOnly() ? "AET"
                                   : "audio only";
  }
  out << id << ',' << mode << ',' << (audio ? "True" : "False") << ',' << label
      << ',' << stats.actors << ',' << stats.clips << ',' << stats.missing_clips
      << ',' << stats.stages << ',' << stats.missing_stages << ','
      << stats.cameras - stats.missing_cameras << ',' << stats.cameras << ','
      << (notes.find_first_of(",\"\r\n") == string::npos ? notes : Quote(notes))
      << '\n';
}

// 两类审计都遍历默认谱面。单曲异常写入对应行并继续，命令退出码保留失败状态。
int ShowAudit(const Rom& rom, const fs::path& dir, bool loading, int pv,
              int branch) {
  auto out = Report(dir / (loading ? "loading-shows.csv" : "audit.csv"),
                    loading ? kLoadingHeader : kAuditHeader, loading);
  Manifest manifest;
  if (loading) {
    manifest.out =
        Report(dir / "loading-references.csv", "pv,kind,name,path,status");
    manifest.gaps = Report(
        dir / "loading-scene-gaps.csv",
        "pv,chart,branch,kind,name,path,status,declaredFields,reachedFields,cues,firstSeconds,lastSeconds,handling");
  }
  int visited = 0, errors = 0, with_motion = 0, videos = 0, animated = 0,
      timed = 0;
  for (const auto& song : rom.songs) {
    if (pv && song.id != pv)
      continue;
    ++visited;
    string id = PvName(song.id);
    try {
      auto chart = song.Choose();
      ShowStats stats;
      if (loading)
        manifest.Scan(rom, song, stats.gaps);
      stats.Inspect(rom, song, chart, branch, loading);
      bool audio = AssetIsFile(song.audio_path);
      bool movie = AssetIsFile(song.movie_path);
      if (OggDuration(song.audio_path) > 0)
        ++timed;
      if (!audio || (!song.MusicOnly() && !stats.actors) ||
          (loading && stats.missing_clips))
        ++errors;
      if (stats.actors)
        ++with_motion;
      if (song.MusicOnly() && movie)
        ++videos;
      if (song.AnimationOnly())
        ++animated;
      auto label = chart ? chart->label : "";
      if (loading) {
        for (auto& gap : stats.gaps)
          gap.Write(manifest.gaps, id, label, branch);
        auto banks = ShowEffects::Load(rom, song);
        const auto& title = stats.title;
        if (title.failed_tiles || banks.missing || banks.unresolved_play)
          ++errors;
        WriteLoading(out, id, label, stats, banks);
      } else {
        WriteSummary(out, id, label, song, audio, movie, stats);
      }
    } catch (const std::exception& e) {
      ++errors;
      std::cerr << "PV" << id << ": " << e.what() << '\n';
      out << id << ",error" << string(loading ? 23 : 10, ',') << Quote(e.what())
          << '\n';
    }
  }
  out.close();
  if (loading) {
    manifest.out.close();
    manifest.gaps.close();
    std::cout
        << manifest.refs << " file references, " << manifest.missing
        << " unresolved. See loading-shows.csv and loading-scene-gaps.csv for scheduled assets.\n";
  }
  std::cout << visited << " songs, " << with_motion << " with indexed motion, "
            << videos << " videos, " << animated << " 2D, " << timed
            << " durations, " << errors << " errors\n";
  return errors || !visited ? 1 : 0;
}

}  // namespace

// 无窗口命令入口。单曲查询允许省略编号，批量审计传入零表示全库。
int Audit(const Rom& rom, const std::filesystem::path& output_dir,
          std::string_view action, int pv, int branch) {
  Require(!rom.songs.empty(), "No songs in ROM");
  const Song* song = pv ? rom.Find(pv) : &rom.songs.front();
  Require(song != nullptr, "No such PV");
  if (action == "--probe")
    return Probe(rom, *song, branch);
  fs::create_directories(output_dir);
  if (action == "--camera-track")
    return CameraTable(rom, *song, output_dir, branch);
  if (action == "--audit-rhythm" || action == "--audit-dsc")
    return ScriptAudit(rom, output_dir, action == "--audit-rhythm", pv, branch);
  if (action == "--audit-loading" || action == "--audit")
    return ShowAudit(rom, output_dir, action == "--audit-loading", pv, branch);
  throw std::invalid_argument("Unknown audit: " + string(action));
}

}  // namespace anydiva
