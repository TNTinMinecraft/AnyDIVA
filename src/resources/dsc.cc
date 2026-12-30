#include "resources/dsc.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <span>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "resources/dsc_internal.h"

// 只解码 DSC 的原始字流与分支时钟。时间轴和逐帧查询分别在投影与采样单元实现。
#include "resources/asset_io.h"

namespace anydiva {
namespace {

constexpr std::size_t kMaxScriptBytes = 0x2bf20;

// 新旧版本的参数个数可能不同，两个宽度均以 32 位字计，不含操作码本身。
struct Operation {
  std::string_view name;
  int argument_count, legacy_argument_count;
  std::string_view meaning;
};

// 文件解码与调试指令检查共用此表，防止两处参数宽度不一致。
constexpr Operation kOperations[] = {
    {"END", 0, 0, "结束脚本"},
    {"TIME", 1, 1, "等待绝对时间"},
    {"MIKU_MOVE", 4, 3, "设置角色位置"},
    {"MIKU_ROT", 2, 1, "设置角色朝向"},
    {"MIKU_DISP", 2, 1, "显示或隐藏演员"},
    {"MIKU_SHADOW", 2, 1, "角色影子旧指令"},
    {"TARGET", 7, 7, "生成节奏目标"},
    {"SET_MOTION", 4, 3, "切换角色动作"},
    {"SET_PLAYDATA", 2, 1, "记录动作基准时间"},
    {"EFFECT", 6, 5, "特效指令占位"},
    {"FADEIN_FIELD", 2, 2, "舞台淡入占位"},
    {"EFFECT_OFF", 1, 1, "关闭特效占位"},
    {"SET_CAMERA", 6, 6, "固定相机占位"},
    {"DATA_CAMERA", 2, 2, "切换数据相机"},
    {"CHANGE_FIELD", 1, 1, "切换或清空场次"},
    {"HIDE_FIELD", 1, 1, "隐藏舞台占位"},
    {"MOVE_FIELD", 3, 3, "移动舞台占位"},
    {"FADEOUT_FIELD", 2, 2, "舞台淡出占位"},
    {"EYE_ANIM", 3, 2, "切换眼睑动画"},
    {"MOUTH_ANIM", 5, 3, "切换口型"},
    {"HAND_ANIM", 5, 4, "切换手势"},
    {"LOOK_ANIM", 4, 3, "切换视线动画"},
    {"EXPRESSION", 4, 3, "切换面部表情"},
    {"LOOK_CAMERA", 5, 4, "视线跟随摄影机"},
    {"LYRIC", 2, 1, "按编号显示歌词"},
    {"MUSIC_PLAY", 0, 0, "启动歌曲播放"},
    {"MODE_SELECT", 2, 1, "切换谱面区段模式"},
    {"EDIT_MOTION", 4, 2, "编辑模式动作"},
    {"BAR_TIME_SET", 2, 2, "设定节拍与基础时长"},
    {"SHADOWHEIGHT", 2, 1, "影子高度旧指令"},
    {"EDIT_FACE", 1, 2, "编辑模式表情"},
    {"MOVE_CAMERA", 21, 19, "插值运镜"},
    {"PV_END", 0, 0, "发出演出结束信号"},
    {"SHADOWPOS", 3, 2, "影子位置旧指令"},
    {"EDIT_LYRIC", 2, 2, "编辑模式定时歌词"},
    {"EDIT_TARGET", 5, 5, "编辑模式目标占位"},
    {"EDIT_MOUTH", 1, 1, "编辑模式口型"},
    {"SET_CHARA", 1, 1, "选择当前演员"},
    {"EDIT_MOVE", 7, 7, "编辑模式平面移动"},
    {"EDIT_SHADOW", 1, 1, "切换当前角色所在组的投影"},
    {"EDIT_EYELID", 1, 1, "编辑模式眼睑"},
    {"EDIT_EYE", 2, 2, "编辑模式视线"},
    {"EDIT_ITEM", 1, 1, "编辑模式道具"},
    {"EDIT_EFFECT", 2, 2, "编辑模式特效"},
    {"EDIT_DISP", 1, 1, "编辑模式显示"},
    {"EDIT_HAND_ANIM", 2, 2, "编辑模式手势旧指令"},
    {"AIM", 3, 3, "选择目标演员"},
    {"HAND_ITEM", 3, 3, "切换手持道具"},
    {"EDIT_BLUSH", 1, 1, "编辑模式面部装备"},
    {"NEAR_CLIP", 2, 2, "近裁面与视场角"},
    {"CLOTH_WET", 2, 1, "衣物湿润度"},
    {"LIGHT_ROT", 3, 3, "灯光旋转空操作"},
    {"SCENE_FADE", 6, 6, "场景颜色渐变"},
    {"TONE_TRANS", 6, 6, "色调区间映射"},
    {"SATURATE", 1, 1, "饱和度"},
    {"FADE_MODE", 1, 1, "场景渐变模式"},
    {"AUTO_BLINK", 2, 2, "自动眨眼"},
    {"PARTS_DISP", 3, 3, "角色部件显隐"},
    {"TARGET_FLYING_TIME", 1, 1, "指定目标飞行时长"},
    {"CHARA_SIZE", 2, 2, "角色体型比例"},
    {"CHARA_HEIGHT_ADJUST", 2, 2, "角色高度调整开关"},
    {"ITEM_ANIM", 4, 4, "控制道具动画"},
    {"CHARA_POS_ADJUST", 4, 4, "微调角色位置"},
    {"SCENE_ROT", 1, 1, "绕 Y 轴旋转场景"},
    {"MOT_SMOOTH", 2, 2, "设置动作平滑时间"},
    {"PV_BRANCH_MODE", 1, 1, "选择演出分支"},
    {"DATA_CAMERA_START", 2, 2, "设定数据相机时间原点"},
    {"MOVIE_PLAY", 1, 1, "启动视频"},
    {"MOVIE_DISP", 1, 1, "视频显示模式"},
    {"WIND", 3, 3, "控制角色风影响"},
    {"OSAGE_STEP", 3, 3, "设置附属物理步长"},
    {"OSAGE_MV_CCL", 3, 3, "设置附属物运动抵消"},
    {"CHARA_COLOR", 2, 2, "切换角色亮度映射"},
    {"SE_EFFECT", 1, 1, "触发 PV 音效"},
    {"EDIT_MOVE_XYZ", 9, 9, "编辑模式三维移动"},
    {"EDIT_EYELID_ANIM", 3, 3, "编辑模式眼睑动画"},
    {"EDIT_INSTRUMENT_ITEM", 2, 2, "编辑模式乐器道具"},
    {"EDIT_MOTION_LOOP", 4, 4, "编辑模式循环动作"},
    {"EDIT_EXPRESSION", 2, 2, "编辑模式表情过渡"},
    {"EDIT_EYE_ANIM", 3, 3, "编辑模式视线过渡"},
    {"EDIT_MOUTH_ANIM", 2, 2, "编辑模式口型过渡"},
    {"EDIT_CAMERA", 24, 24, "编辑模式运镜"},
    {"EDIT_MODE_SELECT", 1, 1, "编辑模式区段选择"},
    {"PV_END_FADEOUT", 2, 2, "启动演出结束淡出"},
    {"TARGET_FLAG", 1, 1, "设置目标组标志"},
    {"ITEM_ANIM_ATTACH", 3, 3, "道具动画附着"},
    {"SHADOW_RANGE", 1, 1, "阴影范围"},
    {"HAND_SCALE", 3, 3, "调整手部缩放"},
    {"LIGHT_POS", 4, 4, "灯光位置"},
    {"FACE_TYPE", 1, 1, "面部类型标记"},
    {"SHADOW_CAST", 2, 2, "投射阴影开关"},
    {"EDIT_MOTION_F", 6, 6, "编辑模式扩展动作"},
    {"FOG", 3, 3, "雾效占位"},
    {"BLOOM", 2, 2, "泛光预设"},
    {"COLOR_COLLE", 3, 3, "色彩校正预设"},
    {"DOF", 3, 3, "景深预设"},
    {"CHARA_ALPHA", 4, 4, "角色透明度过渡"},
    {"AOTO_CAP", 1, 1, "自动捕获开关"},
    {"MAN_CAP", 1, 1, "手动捕获与时间屏障"},
    {"TOON", 3, 3, "卡通渲染参数"},
    {"SHIMMER", 3, 3, "闪烁或热扰动占位"},
    {"ITEM_ALPHA", 4, 4, "道具透明度过渡"},
    {"MOVIE_CUT_CHG", 2, 2, "切换视频片段"},
    {"CHARA_LIGHT", 3, 3, "角色灯预设"},
    {"STAGE_LIGHT", 3, 3, "舞台灯预设"},
    {"AGEAGE_CTRL", 8, 8, "AGEAGE 发型特效控制"},
    {"PSE", 2, 2, "曝光和伽马倍率"},
};
static_assert(std::size(kOperations) == 107);

// 版本和错误偏移均沿用原文件的十六进制表示，方便与字节转储核对。
std::string FormatHex(std::size_t value) {
  std::ostringstream out;
  out << "0x" << std::hex << std::uppercase << value;
  return out.str();
}

// 读取前限制脚本体积并校验 32 位对齐，防止尾部指令被截断。
void CheckScriptLength(std::uintmax_t length, const std::string& name) {
  if (length < 4 || length > kMaxScriptBytes || length % 4)
    throw std::runtime_error(name + ": invalid DSC length " +
                             std::to_string(length));
}

// 旧表口型、手势和表情编号通过各自映射转换，越界时报告原始字节偏移。
void RemapLegacyAnimation(int op, std::span<int> a, const std::string& name,
                          int offset) {
  constexpr int mouth_indices[] = {24, 31, 25, 26, 27, 32, 28, 9, 29, 30};
  constexpr int hand_indices[] = {0, 1, 2, 3, 4, 5, 6, 14, 9, 10, 12, 13};
  constexpr int face_indices[] = {52, 66, 65, 53, 4,  68, 54, 70,
                                  55, 56, 57, 58, 59, 72, 73, 23};
  std::span<const int> indices;
  switch (op) {
    case 19:
      indices = mouth_indices;
      break;
    case 20:
      indices = hand_indices;
      break;
    case 22:
    case 30:
      indices = face_indices;
      break;
    default:
      return;
  }
  int& index = a[op == 20 ? 1 : 0];
  if (static_cast<unsigned>(index) >= indices.size())
    throw std::runtime_error(name + " +" + FormatHex(offset) +
                             ": invalid legacy animation index");
  index = indices[index];
}

}  // namespace

namespace dsc_internal {

// 只为构建时间轴补齐旧参数。原始偏移和参数宽度仍用于调试，包括旧 EDIT_FACE 的双参数形式。
std::span<const int> AdaptLegacyArguments(int op, std::span<const int> args,
                                          std::array<int, 24>& storage) {
  int argument_count = kOperations[op].argument_count;
  if (op == 30 || args.size() == static_cast<std::size_t>(argument_count))
    return args;
  int first = 1;
  switch (op) {
    case 19:
      first = 2;
      break;
    case 27:
      first = 0;
      break;
    case 31:
      first = 0;
      storage[20] = 1000;
      break;
    case 24:
    case 26:
      first = 0;
      storage[1] = -1;
      break;
  }
  std::copy(args.begin(), args.end(), storage.begin() + first);
  return std::span<const int>(storage).first(argument_count);
}

}  // namespace dsc_internal

std::string_view DscCommand::Name() const {
  return kOperations[op].name;
}

std::string_view DscCommand::Meaning() const {
  return kOperations[op].meaning;
}

// 先检查文件长度，再分配缓冲区。内存输入和文件输入共享 decode 的逐指令校验。
DscScript DscScript::Load(const std::filesystem::path& path) {
  auto utf8 = path.filename().u8string();
  return Decode(ReadBytes(path), std::string(utf8.begin(), utf8.end()));
}

std::vector<std::uint8_t> DscScript::ReadBytes(
    const std::filesystem::path& path) {
  auto utf8 = path.filename().u8string();
  std::string name(utf8.begin(), utf8.end());
  AssetInput in(path, std::ios::binary | std::ios::ate);
  if (!in)
    throw std::runtime_error("Cannot open DSC: " + name);
  auto length = static_cast<std::uintmax_t>(in.tellg());
  CheckScriptLength(length, name);
  std::vector<std::uint8_t> bytes(static_cast<std::size_t>(length));
  in.seekg(0);
  if (!in.read(reinterpret_cast<char*>(bytes.data()),
               static_cast<std::streamsize>(length)))
    throw std::runtime_error("Cannot read DSC: " + name);
  return bytes;
}

// 先按小端读出原始字，再按头版本确定每条指令宽度。保留分支独立的音乐原点。
DscScript DscScript::Decode(std::span<const std::uint8_t> bytes,
                            std::string name) {
  CheckScriptLength(bytes.size(), name);
  DscScript result;
  result.name = std::move(name);
  auto& words = result.words_;
  words.reserve(bytes.size() / 4);
  for (std::size_t i = 0; i < bytes.size(); i += 4) {
    auto word = std::uint32_t(bytes[i]) | (std::uint32_t(bytes[i + 1]) << 8) |
                (std::uint32_t(bytes[i + 2]) << 16) |
                (std::uint32_t(bytes[i + 3]) << 24);
    words.push_back(std::bit_cast<std::int32_t>(word));
  }
  auto error = [&](std::size_t p, const std::string& message) {
    return std::runtime_error(result.name + " +" + FormatHex(p * 4) + ": " +
                              message);
  };
  bool header = words.front() >= 0x10000000;
  result.modern = words.front() >= 0x10101514;
  result.version = header ? FormatHex(words.front()) : "legacy";
  if (words.front() > 0x16030121)
    throw error(0, "unsupported DSC version " + result.version);
  result.commands.reserve(words.size() / 4);
  int branch = 0;
  std::optional<int> tick;
  for (std::size_t p = header ? 1 : 0; p < words.size();) {
    int op = words[p];
    if (static_cast<unsigned>(op) >=
        (result.modern ? std::size(kOperations) : 41u))
      throw error(p, "unknown DSC opcode " + std::to_string(op));
    if (!result.modern && op >= 34)
      op += 15;
    auto& info = kOperations[op];
    int argument_count =
        result.modern ? info.argument_count : info.legacy_argument_count;
    if (p + 1 + argument_count > words.size())
      throw error(p, "truncated " + std::string(info.name));
    auto args = std::span<int>(words).subspan(p + 1, argument_count);
    int offset = static_cast<int>(p * 4);
    if (!result.modern)
      RemapLegacyAnimation(op, args, result.name, offset);
    // 2501B4–250226 的游标只前进。若后一个 TIME 已经过期，就在同一轮
    // 继续派发，不能提前执行或重排指令。254D82 预扫节奏目标仍读原始字。
    if (op == 1 && (!tick || args[0] > *tick))
      tick = args[0];
    if (op == 65 && static_cast<unsigned>(args[0]) <= 2) {
      branch = args[0];
      result.has_alternates |= branch != 0;
    }
    DscCommand command{offset, tick, branch, op};
    result.commands.push_back(command);
    if (op == 25) {
      for (int b = 1; b <= 2; ++b)
        if (command.Enabled(b))
          result.music_[b - 1] = tick.value_or(0);
    }
    p += argument_count + 1;
    if (op == 0) {
      if (p != words.size())
        throw error(p, "data after DSC END");
      return result;
    }
  }
  throw error(words.size(), "missing DSC END");
}

// 调试器读取原始参数宽度。偏移指向操作码，其后第一个 32 位字才是参数。
std::span<const int> DscScript::Args(const DscCommand& command) const {
  auto& info = kOperations[command.op];
  return std::span<const int>(words_).subspan(
      command.offset / 4 + 1,
      modern ? info.argument_count : info.legacy_argument_count);
}

int DscScript::MusicTick(int branch) const {
  if (branch != 1 && branch != 2)
    throw std::invalid_argument("DSC branch must be 1 or 2");
  return music_[branch - 1];
}

double DscScript::AudioTime(const DscCommand& c, int branch) const {
  return (double(c.tick.value_or(0)) - MusicTick(branch)) / 100000.;
}

// 二分定位同一时刻的末指令，再反向跳过其他分支，支持向前和向后定位。
int DscScript::LastAt(double audio_seconds, int branch) const {
  int origin = MusicTick(branch);
  auto it = std::upper_bound(commands.begin(), commands.end(), audio_seconds,
                             [origin](double t, const DscCommand& c) {
                               return c.tick &&
                                      t < (double(*c.tick) - origin) / 100000.;
                             });
  while (it != commands.begin()) {
    --it;
    if (it->Enabled(branch))
      return static_cast<int>(it - commands.begin());
  }
  return -1;
}

}  // namespace anydiva
