#include "media/hitsound.h"

#include <algorithm>
#include <array>
#include <climits>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <exception>
#include <filesystem>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include <SDL.h>

#define STB_VORBIS_HEADER_ONLY
#include <stb_vorbis.c>

#include "media/audio_output.h"
#include "platform/number.h"
#include "resources/archive.h"
#include "resources/asset_io.h"
#include "resources/rom.h"

namespace anydiva {
namespace {
namespace fs = std::filesystem;
using hit_internal::Sample;
using Pcm = std::vector<std::int16_t>;
using Fields = std::map<std::string, std::string, std::less<>>;
constexpr int kOutputRate = hit_internal::kSampleRate;
constexpr std::string_view kDefaultCue = "01_button1";

constexpr std::array<const char*, 6> kTables{"btn_se",        "slide_se",
                                             "chainslide_se", "slidertouch_se",
                                             "mix_btn_se",    "mix_slide_se"};
static_assert(kTables.size() == kHitCounts.size());

// 槽位和音效文件路径来自 ROM 表及音效包。滑条的前缀另由表项选择，不拿它拼接文件系统路径。
struct CueField {
  int category;
  const char* field;
  const char* bank;
};

constexpr CueField kCues[]{{0, "se_name", "button.farc"},
                           {1, "se_name", "slide_se.farc"},
                           {2, "first_se_name", "slide_long.farc"},
                           {2, "sub_se_name", "slide_long.farc"},
                           {2, "success_se_name", "slide_long.farc"},
                           {2, "failure_se_name", "slide_long.farc"},
                           {3, "se_name", nullptr},
                           {4, "left_se_name", "farc/mixmode_tap.farc"},
                           {4, "right_se_name", "farc/mixmode_tap.farc"},
                           {5, "loop_se_name", "farc/mixmode_slide.farc"},
                           {5, "end_se_name", "farc/mixmode_slide.farc"}};
static_assert(std::size(kCues) == int(HitCue::kMixEnd) + 1);

// DIVA 音效头中的采样率、帧数和数据长度采用小端序。
std::uint32_t Le32(const std::uint8_t* p) {
  return std::uint32_t(p[0]) | (std::uint32_t(p[1]) << 8) |
         (std::uint32_t(p[2]) << 16) | (std::uint32_t(p[3]) << 24);
}

// 只去除文本字段两端的空白，返回值借用原始缓冲区。
std::string_view Trim(std::string_view s) {
  const auto a = s.find_first_not_of(" \r\n\t");
  if (a == s.npos)
    return {};
  const auto b = s.find_last_not_of(" \r\n\t");
  return s.substr(a, b - a + 1);
}

// 配置表及物件属性表均按 UTF-8 的键值行存储。返回的名称在归档缓冲区释放后仍有效。
Fields ReadFields(std::span<const std::uint8_t> bytes) {
  Fields fields;
  if (bytes.empty() || bytes.size() > (1u << 20))
    return fields;
  std::string_view text(reinterpret_cast<const char*>(bytes.data()),
                        bytes.size());
  if (text.starts_with("\xef\xbb\xbf"))
    text.remove_prefix(3);
  while (!text.empty()) {
    auto line = text.substr(0, text.find('\n'));
    text.remove_prefix(std::min(text.size(), line.size() + 1));
    auto sep = line.find('=');
    if (!sep || sep == line.npos || line.starts_with('#'))
      continue;
    fields[std::string(Trim(line.substr(0, sep)))] = Trim(line.substr(sep + 1));
  }
  return fields;
}

// 解析有限十进制数字。缺少字段或值不完整时保留调用方指定的默认值。
template <class T>
T Number(const Fields& fields, const std::string& name, T fallback) {
  auto i = fields.find(name);
  if (i == fields.end())
    return fallback;
  const std::string& value = i->second;
  T result{};
  auto end = value.data() + value.size();
  auto [ptr, err] = platform::FromChars(value.data(), end, result);
  return err == std::errc{} && ptr == end && std::isfinite(result) ? result
                                                                   : fallback;
}

struct Row {
  HitOption option;
  int order{};
  Fields cues;
};

// data_list 的记录行号与选项 ID 分开处理。排序号只用于显示，不作为偏好存档值。
std::vector<Row> Rows(const fs::path& root, int category) {
  if (category < 0 || category >= int(kTables.size()))
    return {};
  const std::string table = kTables[category];
  const auto file = "gm_" + table;
  const auto data =
      ReadFields(ArchiveRead(root / (file + "_tbl.farc"), file + "_id.bin"));
  const int count = Number(data, table + ".data_list.length", 0);
  if (count < 1 || count > kHitCounts[category])
    return {};
  std::vector<Row> result;
  for (int i = 0; i < count; ++i) {
    const std::string prefix = table + "." + std::to_string(i) + ".";
    const int id = Number(data, prefix + "id", -1);
    auto name = data.find(prefix + "name");
    if (id < 0 || id >= kHitCounts[category] || name == data.end() ||
        name->second.empty() ||
        std::any_of(
            result.begin(), result.end(),
            [id](const Row& r) { return r.option.id == id; }))
      continue;
    Row row{{id, name->second}, Number(data, prefix + "sort_index", id), {}};
    for (const auto& cue : kCues) {
      if (cue.category != category)
        continue;
      auto field = data.find(prefix + cue.field);
      if (field != data.end() && !field->second.empty())
        row.cues.emplace(cue.field, field->second);
    }
    result.push_back(std::move(row));
  }
  std::sort(result.begin(), result.end(), [](const Row& a, const Row& b) {
    return std::tie(a.order, a.option.id) < std::tie(b.order, b.option.id);
  });
  return result;
}

// 对应资源层 ParseChart 的反向映射。EX EXTREME 是 extreme 的第 1 变体。
std::string DifficultyKey(std::string_view label) {
  std::string key(label);
  for (char& c : key)
    if (c >= 'A' && c <= 'Z')
      c += 'a' - 'A';
  if (key == "ex extreme")
    return "extreme.1";
  if (auto split = key.find(' '); split != key.npos)
    key[split] = '.';
  else
    key += ".0";
  return key;
}

// 原版 697295 查询当前难度记录的 +48。独立难度优先于歌曲公共值，缺项回退按钮 A。
std::string SongButton(const fs::path& root, int pv,
                       std::string_view difficulty) {
  if (pv <= 0)
    return std::string(kDefaultCue);
  auto number = std::to_string(pv);
  if (number.size() < 3)
    number.insert(0, 3 - number.size(), '0');
  const auto prefix = "pv_" + number + ".";
  const auto shared_key = prefix + "se_name=";
  const auto chart_key =
      prefix + "difficulty." + DifficultyKey(difficulty) + ".se_name=";
  std::string shared(kDefaultCue), chart;
  Rom rom;
  rom.root = root;
  for (const auto& file : TablePaths(rom, "pv_db.txt")) {
    if (!AssetIsFile(file) || AssetSize(file) > (64u << 20))
      continue;
    AssetInput input(file, std::ios::binary);
    for (std::string line; std::getline(input, line);) {
      if (line.starts_with(shared_key))
        shared = Trim(std::string_view(line).substr(shared_key.size()));
      else if (!difficulty.empty() && line.starts_with(chart_key))
        chart = Trim(std::string_view(line).substr(chart_key.size()));
    }
  }
  return chart.empty() ? shared : chart;
}

// 每张包的 property.txt 只解析一次，回调开始前已释放全部临时归档与索引。
class Source {
 public:
  explicit Source(const fs::path& root) : folder_(root / "sound") {}

  // 名称由表格给出，音量按 property.txt 的条目与包偏置合并。出错不连带其他分类。
  Sample Load(const char* archive, std::string_view cue) {
    if (!archive || cue.empty())
      return {};
    const auto path = folder_ / archive;
    auto [bank, fresh] = properties_.try_emplace(archive);
    if (fresh)
      bank->second =
          hit_internal::Properties(ArchiveRead(path, "property.txt"));
    for (const auto& property : bank->second) {
      if (property.name == cue) {
        const auto data = ArchiveRead(path, property.file);
        auto sample = hit_internal::DecodeDiva(data);
        sample.gain = property.gain;
        // 5ABC60 读取独立的属性表。增长音的 DIVA 头未给出循环边界，
        // 仅在此时补用属性，沿用现有混音器的半开区间约定。
        if (sample.pcm && sample.loop_end == 0 && property.loop_start >= 0 &&
            property.loop_end > property.loop_start) {
          const auto rate = Le32(data.data() + 12);
          const auto begin =
              std::uint64_t(property.loop_start) * kOutputRate / rate;
          const auto end =
              std::uint64_t(property.loop_end) * kOutputRate / rate;
          if (begin < end && end <= sample.pcm->size() / 2) {
            sample.loop_begin = begin;
            sample.loop_end = end;
          }
        }
        // 5ACA89 将毫秒数乘 0.001。预先换算成输出帧，回调不依赖界面刷新率。
        sample.release_frames = std::size_t(
            std::llround(std::clamp(property.release_ms, 0.f, 60000.f) * .001 *
                         kOutputRate));
        return sample;
      }
    }
    return {};
  }

 private:
  fs::path folder_;
  std::map<std::string, std::vector<hit_internal::Property>, std::less<>>
      properties_;
};

// 原版两段升级音乐均为 44.1 kHz 立体声。只接受有界的短音轨，按原长度
// 播放一次，不挪用菜单试听的循环或歌曲时钟，也不另开 SDL 设备。
Sample RankJingle(const fs::path& root, bool maxed) {
  const auto name =
      maxed ? "jingle_ft_rank_up_max.ogg" : "jingle_ft_rank_up.ogg";
  AssetInput file(root / "sound" / "bgm" / name,
                  std::ios::binary | std::ios::ate);
  const std::streamoff size = file.tellg();
  if (size <= 0 || size > 8 * 1024 * 1024)
    return {};
  std::vector<unsigned char> data(static_cast<std::size_t>(size));
  if (!file.seekg(0).read(reinterpret_cast<char*>(data.data()), size))
    return {};
  int error{};
  std::unique_ptr<stb_vorbis, decltype(&stb_vorbis_close)> decoder(
      stb_vorbis_open_memory(data.data(), int(size), &error, nullptr),
      stb_vorbis_close);
  if (!decoder)
    return {};
  const auto info = stb_vorbis_get_info(decoder.get());
  if (info.channels != 2 || info.sample_rate != kOutputRate)
    return {};
  const auto frames = stb_vorbis_stream_length_in_samples(decoder.get());
  if (!frames || frames > 15 * kOutputRate)
    return {};
  auto pcm = std::make_shared<Pcm>(frames * 2);
  if (stb_vorbis_get_samples_short_interleaved(decoder.get(), 2, pcm->data(),
                                               int(pcm->size())) != int(frames))
    return {};
  return {std::move(pcm), 1.f, true};
}

// 三个文件独立降级，缺一项时其他声音仍能正常触发。
template <class Loader>
Sample OptionalSample(float volume, Loader load) noexcept {
  if (!std::isfinite(volume) || volume <= 0)
    return {};
  try {
    auto sample = load();
    sample.gain *= std::min(volume, 1.f);
    return sample;
  } catch (const std::exception&) {
    return {};
  }
}

// 普通按钮标准项走 PV 表，自选项直接查表。触摸事件未带区间时取滑条的首个音区。
Sample Resolve(Source& source, const fs::path& root, const Row& row,
               const CueField& cue, int pv, std::string_view difficulty) {
  auto item = row.cues.find(cue.field);
  if (cue.category == 0) {
    auto name = row.option.id == 0       ? SongButton(root, pv, difficulty)
                : item == row.cues.end() ? std::string{}
                                         : item->second;
    auto sample = source.Load(cue.bank, name);
    return sample.pcm ? sample : source.Load(cue.bank, kDefaultCue);
  }
  if (item == row.cues.end())
    return {};
  if (cue.category == 3) {
    if (item->second == "slide_windchime")
      return source.Load("slide_windchime.farc", "slide_windchime_01");
    if (item->second == "slide_laser")
      return source.Load("slide_laser.farc", "slide_laser_01");
    return {};
  }
  return source.Load(cue.bank, item->second);
}
}  // namespace

std::vector<HitOption> HitOptions(const fs::path& root, int category) {
  std::vector<HitOption> result;
  try {
    for (auto& row : Rows(root, category))
      result.push_back(std::move(row.option));
  } catch (const std::exception&) {
    // 音效表是可选资源，损坏时不影响同页其他分类或整首乐曲。
    result.clear();
  }
  return result;
}

namespace hit_internal {
std::vector<Property> Properties(std::span<const std::uint8_t> data) {
  auto fields = ReadFields(data);
  auto bias = std::max(0.f, Number(fields, "volume_bias", 1.f));
  std::vector<Property> result;
  for (const auto& [key, cue] : fields) {
    if (!key.ends_with(".name") || cue.empty())
      continue;
    auto prefix = key.substr(0, key.size() - 5);
    auto file = fields.find(prefix + ".file_name");
    if (file == fields.end() || file->second.empty())
      continue;
    auto gain = std::max(0.f, Number(fields, prefix + ".volume", 1.f));
    result.push_back({cue, file->second, std::min(1.f, bias * gain),
                      Number(fields, prefix + ".loop_start", -1),
                      Number(fields, prefix + ".loop_end", -1),
                      Number(fields, prefix + ".release_time", 0.f)});
  }
  return result;
}

// 解码 DIVA 的 4 位差分音效。左右声道独立维护预测状态，单声道复制到两侧。
Sample DecodeDiva(std::span<const std::uint8_t> data) {
  if (data.size() < 64 || std::memcmp(data.data(), "DIVA", 4))
    return {};
  const auto bytes = Le32(data.data() + 8), rate = Le32(data.data() + 12);
  const auto count = Le32(data.data() + 16), channels = Le32(data.data() + 28);
  if ((channels != 1 && channels != 2) || rate < 8000 || rate > 192000 ||
      !count || count > std::uint64_t(rate) * 60 ||
      bytes != (std::uint64_t(count) * channels + 1) / 2 ||
      bytes > data.size() - 64)
    return {};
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
  int value[2]{}, index[2]{};
  auto next = [&](int channel, int code) {
    const int step = kSteps[index[channel]];
    int delta = step >> 3;
    if (code & 4)
      delta += step;
    if (code & 2)
      delta += step >> 1;
    if (code & 1)
      delta += step >> 2;
    value[channel] = std::clamp(value[channel] + ((code & 8) ? -delta : delta),
                                -32768, 32767);
    index[channel] = std::clamp(index[channel] + kShifts[code & 7], 0, 88);
    return value[channel];
  };
  Pcm native(size_t(count) * 2);
  for (size_t frame = 0; frame < count; ++frame) {
    const auto packed = data[64 + (channels == 2 ? frame : frame / 2)];
    const int left =
        next(0, channels == 2 ? (packed >> 4)
                              : ((frame & 1) ? packed & 15 : packed >> 4));
    const int right = channels == 2 ? next(1, packed & 15) : left;
    native[frame * 2] = std::int16_t(left);
    native[frame * 2 + 1] = std::int16_t(right);
  }
  const size_t out_frames =
      (std::uint64_t(count) * kOutputRate + rate - 1) / rate;
  auto out = std::make_shared<Pcm>(out_frames * 2);
  bool signal = false;
  for (size_t i = 0; i < out_frames; ++i) {
    const auto pos = std::uint64_t(i) * rate;
    const size_t j = std::min<size_t>(pos / kOutputRate, count - 1);
    const float f = float(pos % kOutputRate) / kOutputRate;
    const int a0 = native[j * 2], a1 = native[j * 2 + 1];
    const size_t k = std::min(j + 1, size_t(count - 1));
    const int b0 = native[k * 2], b1 = native[k * 2 + 1];
    (*out)[i * 2] =
        std::int16_t(std::clamp(double(a0 + f * (b0 - a0)), -32768.0, 32767.0));
    (*out)[i * 2 + 1] =
        std::int16_t(std::clamp(double(a1 + f * (b1 - a1)), -32768.0, 32767.0));
    if (std::abs(int((*out)[i * 2])) > 8 ||
        std::abs(int((*out)[i * 2 + 1])) > 8)
      signal = true;
  }
  Sample result{std::move(out), 1.f, signal};
  const auto begin = Le32(data.data() + 20), end = Le32(data.data() + 24);
  if (end > begin && end <= count) {
    result.loop_begin = std::uint64_t(begin) * kOutputRate / rate;
    result.loop_end = std::uint64_t(end) * kOutputRate / rate;
  }
  return result;
}

// 697247 在试听前清除第 3 组。699470 的连滑与触摸分支使用完整演示音，
// Mix 两类则分别选择左侧音及循环段，在菜单中均只播放一次。
Sample Preview(const fs::path& root, int category, int id, int pv,
               std::string_view difficulty) {
  Source source(root);
  for (const auto& row : Rows(root, category)) {
    if (row.option.id != id)
      continue;
    if (category == 2)
      return source.Load(
          "se_ft.farc",
          std::string("se_ft_option_preview_chain_slide_") + char('a' + id));
    if (category == 3)
      return source.Load("se_ft.farc", id ? "se_ft_option_preview_laser"
                                          : "se_ft_option_preview_windchime");
    for (const auto& cue : kCues)
      if (cue.category == category)
        return Resolve(source, root, row, cue, pv, difficulty);
  }
  return {};
}
}  // namespace hit_internal

struct HitSound::State {
  // 每条短音独立推进，连滑和 Mix 持续音有专属槽，不会被高频按键挤掉。
  struct Voice {
    const Sample* sound{};
    size_t frame{};
    size_t release_left{};
  };

  // 结算声部只在有经验奖励的界面创建。声部借用同一对象内的样本，提交后不移动。
  struct RankSounds {
    Sample gauge, light, jingle;
    Voice counting, flash, music;
    // 一次演奏最多跨一档。两次计数都可能短于 1.2 秒，尾音要能各自正常衰减。
    std::array<Voice, 2> fading{};
    std::size_t next_fade{};
    bool growing{}, triggered{};

    // 648D34 停止旧档增长声，648E54 在切档后有剩余点数时重新启动。
    // 保留上一段的释放尾音，升级提示与背景音乐不因切档或重复绘制重启。
    void Update(bool active, float effect_frame) noexcept {
      if (active != growing) {
        growing = active;
        if (active && gauge.pcm) {
          counting = {&gauge};
        } else if (counting.sound) {
          if (gauge.release_frames) {
            fading[next_fade] = {&gauge, counting.frame, gauge.release_frames};
            next_fade = (next_fade + 1) % fading.size();
          }
          counting = {};
        }
      }
      if (!triggered && std::isfinite(effect_frame) && effect_frame >= 0) {
        triggered = true;
        if (light.pcm)
          flash = {&light};
        if (jingle.pcm)
          music = {&jingle};
      }
    }
  };

  fs::path rom_root;
  std::unique_ptr<RankSounds> rank;
  SDL_AudioDeviceID device{};
  std::array<Sample, std::size(kCues)> sounds;
  std::array<Voice, 16> voices{};
  Voice chain, loop;
  size_t next{};
  float gain = 1.f;

  ~State() {
    if (device)
      SDL_CloseAudioDevice(device);
  }

  // 装载阶段解码所选事件。音效包单独失败时保留其他事件及歌曲时钟。
  void Load(const fs::path& root, int pv, const HitSelection& selection,
            std::string_view difficulty) {
    Source source(root);
    for (int group = 0; group < int(kTables.size()); ++group) {
      std::vector<Row> rows;
      try {
        rows = Rows(root, group);
      } catch (const std::exception&) {
        // 老版资源可能只有 button.farc 而没有菜单表。仍可按歌曲播放按钮音。
      }
      const Row fallback{{0, {}}, 0, {}};
      const Row* chosen = nullptr;
      for (const auto& row : rows) {
        if (row.option.id == selection[group]) {
          chosen = &row;
          break;
        }
        if (row.option.id == 0)
          chosen = &row;
      }
      if (!chosen && group != 0)
        continue;
      for (size_t i = 0; i < sounds.size(); ++i) {
        if (kCues[i].category != group)
          continue;
        try {
          sounds[i] = Resolve(source, root, chosen ? *chosen : fallback,
                              kCues[i], pv, difficulty);
        } catch (const std::exception&) {
          // 不在输入线程重试失败的文件访问。
        }
      }
    }
  }

  // SDL 串行化回调和主线程事件。静音实例没有设备，调用方负责顺序推进。
  void Lock() const {
    if (device)
      SDL_LockAudioDevice(device);
  }

  void Unlock() const {
    if (device)
      SDL_UnlockAudioDevice(device);
  }

  // 对应音效缺失时仍处理结束事件，避免上一条持续音残留。
  void Trigger(HitCue cue) {
    const auto index = static_cast<size_t>(cue);
    if (index >= sounds.size())
      return;
    const auto& clip = sounds[index];
    if (cue == HitCue::kChainSuccess || cue == HitCue::kChainFailure)
      chain = {};
    if (cue == HitCue::kMixEnd)
      loop = {};
    if (!clip.pcm)
      return;
    Voice start{&clip, 0};
    if (cue == HitCue::kChainFirst)
      chain = start;
    else if (cue == HitCue::kMixLoop)
      loop = start;
    else {
      voices[next] = start;
      next = (next + 1) % voices.size();
    }
  }

  // 持续段只有有效的原始循环边界才回绕。普通按键可重叠，音量变化对活动声部立即生效。
  static void Add(Voice& voice, std::span<std::int16_t> output, bool repeat,
                  float volume) noexcept {
    if (!voice.sound)
      return;
    const auto& s = *voice.sound;
    const auto& pcm = *s.pcm;
    const bool looping = repeat && s.loop_end > s.loop_begin;
    const auto end = looping ? s.loop_end : pcm.size() / 2;
    const float gain = volume * s.gain;
    for (size_t i = 0; i < output.size(); i += 2) {
      // 5ADAEE 按剩余释放时间与总时长之比衰减，在输出采样上推进线性包络。
      float level = gain;
      if (voice.release_left)
        level *= float(voice.release_left) / float(s.release_frames);
      for (int channel = 0; channel < 2; ++channel) {
        int sample =
            output[i + channel] +
            int(std::nearbyint(float(pcm[2 * voice.frame + channel]) * level));
        output[i + channel] = std::int16_t(std::clamp(sample, -32768, 32767));
      }
      if (voice.release_left && !--voice.release_left) {
        voice = {};
        break;
      }
      if (++voice.frame == end) {
        if (!looping) {
          voice = {};
          break;
        }
        voice.frame = s.loop_begin;
      }
    }
  }

  // 在同一入口处理离线和实际回调。回调仅访问预解码样本与固定声部，不分配也不读盘。
  static void SDLCALL Mix(void* userdata, Uint8* output, int bytes) noexcept {
    auto& state = *static_cast<State*>(userdata);
    if (bytes <= 0)
      return;
    std::memset(output, 0, size_t(bytes));
    std::span<std::int16_t> stereo(reinterpret_cast<std::int16_t*>(output),
                                   size_t(bytes) / 4 * 2);
    Add(state.chain, stereo, true, state.gain);
    Add(state.loop, stereo, true, state.gain);
    for (auto& voice : state.voices)
      Add(voice, stereo, false, state.gain);
    if (auto* rank = state.rank.get()) {
      for (auto& voice : rank->fading)
        Add(voice, stereo, true, 1.f);
      Add(rank->counting, stereo, true, 1.f);
      Add(rank->flash, stereo, false, 1.f);
      Add(rank->music, stereo, false, 1.f);
    }
  }
};

HitSound::HitSound(const fs::path& root, int pv, const HitSelection& selection,
                   std::string_view difficulty, bool silent) noexcept {
  try {
    if (!silent && !(SDL_WasInit(SDL_INIT_AUDIO) & SDL_INIT_AUDIO))
      return;
    auto sound = std::make_unique<State>();
    sound->rom_root = root;
    sound->Load(root, pv, selection, difficulty);
    if (silent) {
      state_ = std::move(sound);
      return;
    }
    if (std::none_of(sound->sounds.begin(), sound->sounds.end(),
                     [](const Sample& s) { return s.pcm != nullptr; }))
      return;
    SDL_AudioSpec spec{};
    spec.freq = kOutputRate;
    spec.channels = 2;
    spec.format = AUDIO_S16SYS;
    spec.samples = 256;
    spec.callback = State::Mix;
    spec.userdata = sound.get();
    sound->device = OpenAudioOutput(spec);
    if (!sound->device)
      return;
    state_ = std::move(sound);
    SDL_PauseAudioDevice(state_->device, 0);
  } catch (...) {
    // 打击音可选。输出设备或资源失效时仍允许进入谱面。
  }
}

HitSound::~HitSound() = default;

bool HitSound::DeviceRemoved(std::uint32_t id) noexcept {
  if (!id || !state_ || id != state_->device)
    return false;
  state_.reset();
  return true;
}

void HitSound::Tap(HitCue cue) noexcept {
  if (!state_)
    return;
  state_->Lock();
  state_->Trigger(cue);
  state_->Unlock();
}

void HitSound::PrepareRank(bool will_level, bool will_max, float sfx_volume,
                           float music_volume) noexcept {
  if (!state_)
    return;
  ResetRank();
  // 只在调用线程解码。持有设备锁的时间里仅换入新声部，不读文件或分配样本。
  try {
    auto rank = std::make_unique<State::RankSounds>();
    Source source(state_->rom_root);
    rank->gauge = OptionalSample(sfx_volume, [&] {
      return source.Load("se_ft.farc", "se_ft_result_rankgage_up_01");
    });
    if (will_level) {
      rank->light = OptionalSample(sfx_volume, [&] {
        return source.Load("se_result.farc", "lev_gauge_light01");
      });
      rank->jingle = OptionalSample(
          music_volume, [&] { return RankJingle(state_->rom_root, will_max); });
    }
    state_->Lock();
    state_->rank = std::move(rank);
    state_->Unlock();
  } catch (const std::exception&) {
    // 声部不可用时仍由界面时钟推进结算，不影响已提交的成绩。
  }
}

void HitSound::UpdateRank(bool growing, float effect_frame) noexcept {
  if (!state_ || !state_->rank)
    return;
  state_->Lock();
  state_->rank->Update(growing, effect_frame);
  state_->Unlock();
}

void HitSound::ResetRank() noexcept {
  if (!state_ || !state_->rank)
    return;
  // 失去设备回调的引用后，才在主线程回收结算样本。
  state_->Lock();
  auto retired = std::move(state_->rank);
  state_->Unlock();
}

void HitSound::Stop() noexcept {
  if (!state_)
    return;
  state_->Lock();
  state_->voices = {};
  state_->chain = {};
  state_->loop = {};
  state_->next = 0;
  auto retired = std::move(state_->rank);
  state_->Unlock();
}

void HitSound::SetVolume(float volume) noexcept {
  if (!state_ || !std::isfinite(volume))
    return;
  state_->Lock();
  state_->gain = std::clamp(volume, 0.f, 1.f);
  state_->Unlock();
}

bool HitSound::MixOffline(std::span<std::int16_t> stereo) noexcept {
  if (!state_ || state_->device || stereo.empty() || stereo.size() % 2 ||
      stereo.size_bytes() > INT_MAX)
    return false;
  State::Mix(state_.get(), reinterpret_cast<Uint8*>(stereo.data()),
             int(stereo.size_bytes()));
  return true;
}
}  // namespace anydiva
