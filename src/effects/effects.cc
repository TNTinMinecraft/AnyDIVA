#include "effects/effects.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <iterator>
#include <stdexcept>
#include <string_view>

#include "platform/number.h"
#include "resources/archive.h"
#include "resources/asset_io.h"
#include "resources/dsc.h"
#include "resources/rom.h"

namespace anydiva {
namespace {
namespace fs = std::filesystem;
using Text = std::string_view;
using Members = std::map<std::string, std::size_t>;
constexpr int kMaxBytes = 64 << 20, kMaxMember = 16 << 20, kMaxFiles = 2048;

std::string Lower(Text value) {
  std::string key(value);
  for (auto& c : key)
    if (c >= 'A' && c <= 'Z')
      c += 'a' - 'A';
  return key;
}

int Integer(Text s) {
  if (s.empty() || s.front() < '0' || s.front() > '9')
    return -1;
  int result;
  auto [end, error] = std::from_chars(s.data(), s.data() + s.size(), result);
  return error == std::errc{} && end == s.data() + s.size() ? result : -1;
}

int Slot(Text tag, Text prefix) {
  return tag.starts_with(prefix) ? Integer(tag.substr(prefix.size())) : -1;
}

void Warning(ShowEffects& out, const std::string& text) {
  if (!out.notes.empty())
    out.notes += " | ";
  out.notes += text;
}

std::vector<std::string> ReadList(Text data) {
  auto word = [&](std::size_t at) {
    auto p = reinterpret_cast<const unsigned char*>(data.data() + at);
    return std::uint32_t(p[0]) | p[1] << 8 | p[2] << 16 |
           std::uint32_t(p[3]) << 24;
  };
  if (data.size() < 12)
    throw std::runtime_error("short LIST");
  auto p = word(8);
  if (p < 12 || p > data.size() - 12 || data.substr(p, 4) != "GEFF")
    throw std::runtime_error("missing GEFF");
  auto header = word(p + 8);
  if (header < 12 || header > data.size() - p - 4)
    throw std::runtime_error("GEFF header");
  p += header;
  auto count = word(p);
  if (count > 65536 || count > (data.size() - p - 4) / 128)
    throw std::runtime_error("GEFF count");
  std::vector<std::string> names;
  names.reserve(count);
  for (unsigned i = 0; i < count; ++i) {
    auto name = data.substr(p + 4 + i * 128, 128);
    auto n = name.find('\0');
    if (n == 0 || n == Text::npos)
      throw std::runtime_error("GEFF name");
    names.push_back(Lower(name.substr(0, n)));
  }
  return names;
}

// Defer publication until every member and every cross-reference is valid.
struct Pending {
  std::vector<ShowEffects::Member> data;
  Members names;

  std::size_t Require(const std::string& name, Text signature) const {
    auto found = names.find(Lower(name));
    if (found != names.end()) {
      const auto& bytes = data[found->second].data;
      if (Text(reinterpret_cast<const char*>(bytes.data()), bytes.size())
              .starts_with(signature))
        return found->second;
    }
    throw std::runtime_error("missing or invalid " + name);
  }

  Text ReadText(const std::string& name, Text signature) const {
    const auto& bytes = data[Require(name, signature)].data;
    return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
  }

  Members ReadSounds() {
    Text file = ReadText("property.txt", "#pro");
    if (file.size() > (1u << 20))
      throw std::runtime_error("sound property size");
    std::map<Text, Text> fields;
    while (!file.empty()) {
      auto eol = file.find_first_of("\r\n");
      Text row = file.substr(0, eol);
      file.remove_prefix(eol == file.npos ? file.size() : eol + 1);
      auto eq = row.find('=');
      if (eq != row.npos && eq > 0)
        fields[row.substr(0, eq)] = row.substr(eq + 1);
    }
    int count = Integer(fields["max"]);
    if (count < 1 || count > kMaxFiles)
      throw std::runtime_error("invalid property count");
    auto gain = [&](Text key) {
      auto it = fields.find(key);
      if (it == fields.end())
        return 1.f;
      Text s = it->second;
      float g{};
      auto [end, ec] = platform::FromChars(s.data(), s.data() + s.size(), g);
      if (ec != std::errc{} || end != s.data() + s.size() ||
          !(g >= 0 && g <= 8))
        throw std::runtime_error("invalid sound volume");
      return g;
    };
    float bias = gain("volume_bias");
    Members result;
    for (int i = 1; i <= count; ++i) {
      std::string key = std::to_string(i);
      auto cue = fields.find(key + ".name"),
           name = fields.find(key + ".file_name");
      if (cue == fields.end() || name == fields.end())
        throw std::runtime_error("missing sound property " + key);
      auto idx = Require(std::string(name->second), "DIVA");
      data[idx].gain = bias * gain(key + ".volume");
      if (!result.emplace(Lower(cue->second), idx).second)
        throw std::runtime_error("duplicate sound " + key);
    }
    return result;
  }
};

void ReadBank(ShowEffects& out, const fs::path& path, bool particle) {
  auto stem = path.stem().string();
  try {
    if (!AssetIsFile(path) || AssetSize(path) < 12 ||
        AssetSize(path) > kMaxBytes)
      throw std::runtime_error("invalid archive");
    Pending pending;
    int remaining = kMaxBytes - out.bytes;
    for (auto& entry : ArchiveNames(path)) {
      if (remaining <= 0 || out.index.size() + pending.data.size() >= kMaxFiles)
        throw std::runtime_error("show effect limit");
      if (!pending.names.emplace(Lower(entry), pending.data.size()).second)
        throw std::runtime_error("duplicate member " + entry);
      auto data = ArchiveRead(path, entry);
      if (data.size() < 4)
        throw std::runtime_error("empty member " + entry);
      if (data.size() > kMaxMember || data.size() > std::size_t(remaining))
        throw std::runtime_error("show effect limit");
      remaining -= int(data.size());
      pending.data.push_back({stem, entry, std::move(data)});
    }
    if (particle) {
      pending.Require(stem + ".drs", "DVRS");
      pending.Require(stem + ".dve", "DVEF");
      auto names = ReadList(pending.ReadText(stem + ".lst", "LIST"));
      for (int i = 0; i < int(names.size()); ++i)
        out.particles[names[i]].push_back({stem, i});
      ++out.particle_banks;
    } else {
      for (auto& [name, index] : pending.ReadSounds())
        out.sound_index[name] = out.index.size() + index;
      ++out.sound_banks;
      out.sounds = int(out.sound_index.size());
    }
    out.index.insert(out.index.end(),
                     std::make_move_iterator(pending.data.begin()),
                     std::make_move_iterator(pending.data.end()));
    out.members = int(out.index.size());
    out.bytes = kMaxBytes - remaining;
  } catch (const std::runtime_error& error) {
    ++out.missing;
    Warning(out, stem + " / " + error.what());
  }
}

// A stereo DIVA byte holds one sample per channel, high nibble first.
// Each channel keeps its own IMA predictor and index for the whole clip.
struct Predictor {
  int value{}, index{};

  std::int16_t Next(int code) {
    static constexpr int kSteps[]{
        7,     8,     9,     10,    11,    12,    13,    14,    16,    17,
        19,    21,    23,    25,    28,    31,    34,    37,    41,    45,
        50,    55,    60,    66,    73,    80,    88,    97,    107,   118,
        130,   143,   157,   173,   190,   209,   230,   253,   279,   307,
        337,   371,   408,   449,   494,   544,   598,   658,   724,   796,
        876,   963,   1060,  1166,  1282,  1411,  1552,  1707,  1878,  2066,
        2272,  2499,  2749,  3024,  3327,  3660,  4026,  4428,  4871,  5358,
        5894,  6484,  7132,  7845,  8630,  9493,  10442, 11487, 12635, 13899,
        15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767};
    static constexpr int kShifts[]{-1, -1, -1, -1, 2, 4, 6, 8};
    int step = kSteps[index], delta = step >> 3;
    if (code & 4)
      delta += step;
    if (code & 2)
      delta += step >> 1;
    if (code & 1)
      delta += step >> 2;
    value = std::clamp(value + (code & 8 ? -delta : delta), -32768, 32767);
    index = std::clamp(index + kShifts[code & 7], 0, 88);
    return static_cast<std::int16_t>(value);
  }
};

struct Voice {
  std::span<const std::uint8_t> bytes;
  std::int64_t start;
  int source_rate;
  float gain;

  Voice(const ShowEffects::Member& member, std::int64_t first)
      : start(first), gain(member.gain) {
    const auto& data = member.data;
    if (data.size() < 64 ||
        Text(reinterpret_cast<const char*>(data.data()), 4) != "DIVA")
      throw std::runtime_error("invalid DIVA header");
    auto read = [&](int i) {
      return data[i] | data[i + 1] << 8 | data[i + 2] << 16 |
             std::uint32_t(data[i + 3]) << 24;
    };
    auto n = read(16), rate = read(12);
    if (rate < 8000 || rate > 192000 || !n || n > rate * 60 || read(28) != 2 ||
        read(8) != n || n > data.size() - 64)
      throw std::runtime_error("invalid stereo DIVA data");
    bytes = std::span(data).subspan(64, n);
    source_rate = int(rate);
  }

  void Add(std::span<std::int16_t> pcm, int rate) const {
    Predictor left, right;
    std::array<int, 2> prev{}, next{};
    std::int64_t decoded = -1;
    for (std::int64_t i = std::max<std::int64_t>(0, start);
         i < std::int64_t(pcm.size() / 2); ++i) {
      auto pos = (i - start) * source_rate;
      auto j = pos / rate;
      if (j >= std::int64_t(bytes.size()))
        break;
      // Even on a downsample or truncated lead-in, consume all skipped codes.
      while (decoded < j + 1) {
        prev = next;
        if (++decoded < std::int64_t(bytes.size())) {
          int b = bytes[decoded];
          next = {left.Next(b >> 4), right.Next(b & 15)};
        }
      }
      float f = float(pos % rate) / rate;
      for (int c = 0; c < 2; ++c) {
        auto& dst = pcm[i * 2 + c];
        int value =
            dst + int(std::lround((prev[c] + (next[c] - prev[c]) * f) * gain));
        dst = static_cast<std::int16_t>(std::clamp(value, -32768, 32767));
      }
    }
  }
};
}  // namespace

int ShowEffects::MixSounds(const Song& song, const ChartTimeline& timeline,
                           std::span<std::int16_t> pcm, int rate) const {
  if (rate < 8000 || rate > 192000 || pcm.size() % 2)
    throw std::invalid_argument("invalid stereo PCM");
  std::vector<Voice> voices;
  const auto& script = timeline.script;
  // Resolve and validate all cues before modifying the song.
  for (const auto& cmd : script.commands) {
    if (cmd.op != 73 || !cmd.Enabled(timeline.branch))
      continue;
    auto name = song.effect_sound_names.find(script.Args(cmd)[0]);
    if (name == song.effect_sound_names.end())
      throw std::runtime_error("missing SE_EFFECT name");
    auto it = sound_index.find(Lower(name->second));
    if (it == sound_index.end() || it->second >= index.size())
      throw std::runtime_error("missing SE_EFFECT sound " + name->second);
    auto start = std::llround(script.AudioTime(cmd, timeline.branch) * rate);
    if (start >= std::int64_t(pcm.size() / 2))
      continue;
    if (voices.size() == 128)
      throw std::runtime_error("too many SE_EFFECT cues");
    voices.emplace_back(index[it->second], start);
  }
  for (const auto& voice : voices)
    voice.Add(pcm, rate);
  return int(voices.size());
}

ShowEffects ShowEffects::Load(const Rom& rom, const Song& song) {
  ShowEffects out;
  std::map<std::string, std::string> requested;
  for (const auto& [field, values] : song.field_data) {
    for (auto& [tag, value] : values) {
      if (Slot(tag, "effect_rs_list.") >= 0)
        requested.try_emplace(Lower(value), value);
      else if (int index = Slot(tag, "play_eff_list."); index >= 0) {
        out.events.push_back({field, true, index, value});
        ++out.play;
      } else if (int index = Slot(tag, "stop_eff_list."); index >= 0) {
        out.events.push_back({field, false, index, value});
        ++out.stop;
      }
    }
  }
  // A bank may be shared across songs, and local banks are sometimes
  // absent from the field list. Event names identify effects inside banks.
  std::string id = std::to_string(song.id);
  std::string prefix =
      "eff_pv" + std::string(id.size() < 3 ? 3 - id.size() : 0, '0') + id;
  try {
    auto folder = rom.Local("particle");
    if (AssetIsDirectory(folder)) {
      for (const auto& entry : AssetFiles(folder)) {
        if (Lower(entry.extension().string()) != ".farc")
          continue;
        auto stem = Lower(entry.stem().string());
        if (!requested.erase(stem) && !stem.starts_with(prefix))
          continue;
        ReadBank(out, entry, true);
      }
    }
  } catch (const std::runtime_error& error) {
    Warning(out, std::string("particle / ") + error.what());
  }
  for (auto& [key, name] : requested) {
    ++out.missing;
    Warning(out, name + " / missing particle bank");
  }
  for (auto& cue : out.events) {
    if (out.particles.contains(Lower(cue.name)))
      continue;
    if (cue.play)
      ++out.unresolved_play;
    else
      ++out.unresolved_stop;
    Warning(out, "field " + std::to_string(cue.field) +
                     (cue.play ? " play " : " stop ") +
                     std::to_string(cue.slot) + " / " + cue.name);
  }
  if (!song.effect_sound.empty())
    ReadBank(out, song.effect_sound, false);
  return out;
}
}  // namespace anydiva
