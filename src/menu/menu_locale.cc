#include "menu/menu_locale.h"

#include <algorithm>
#include <utility>

#include "resources/asset_io.h"
#include "resources/loose_locale.h"

namespace anydiva {
std::string_view MenuLanguageCode(std::string_view input) noexcept {
  if (input.empty() || input.size() > 16)
    return {};
  std::array<char, 16> text{};
  std::transform(input.begin(), input.end(), text.begin(), [](char c) {
    if (c == '_')
      return '-';
    return c >= 'A' && c <= 'Z' ? char(c + 'a' - 'A') : c;
  });
  std::string_view value(text.data(), input.size());
  for (const auto& entry : kMenuLanguages)
    if (entry.code == value)
      return entry.code;
  if (value == "base" || value == "jp" || value == "ja-jp")
    return "ja";
  if (value == "zh" || value == "zh-cn" || value == "zh-hans" ||
      value == "zh-sg")
    return "cn";
  if (value == "zh-tw" || value == "zh-hant" || value == "zh-hk")
    return "tw";
  if (value == "en-us" || value == "en-gb")
    return "en";
  if (value == "fr-fr")
    return "fr";
  if (value == "de" || value == "de-de")
    return "ge";
  if (value == "it-it")
    return "it";
  if (value == "ko" || value == "ko-kr")
    return "kr";
  if (value == "es" || value == "es-es")
    return "sp";
  return {};
}

MenuLocale::MenuLocale(const Rom& rom, std::string_view language)
    : base_(&rom) {
  auto code = MenuLanguageCode(language);
  if (code.empty())
    return;
  // 切换 UI 语言只替换 AET/SPR 的读取视图，保留当前曲库、正在解码的音视频与 DLC 选择。
  if (rom.mount) {
    if (auto mount = rom.mount->LanguageOverlay(code == "ja" ? "base" : code)) {
      overlay_ = std::make_unique<Rom>();
      overlay_->root = mount->Root();
      overlay_->mount = std::move(mount);
      overlay_->source = rom.source;
    }
    active_ = code;
    return;
  }
  if (code == "ja")
    return;
  const auto art = LooseLanguageArt(rom.root, code);
  if (!art.empty()) {
    overlay_ = std::make_unique<Rom>();
    overlay_->root = art.parent_path();
    active_ = code;
  }
}

bool MenuLocale::HasPair(const std::string& stem) const {
  if (!overlay_ || stem.empty() || stem.size() > 128 ||
      stem.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_") !=
          std::string::npos)
    return false;
  try {
    return AssetIsFile(sprites::AnimationPath(overlay_->root, stem)) &&
           (AssetIsFile(overlay_->Local("2d/spr_" + stem + ".farc")) ||
            AssetIsFile(overlay_->Local("2d/spr_" + stem + ".bin")));
  } catch (const std::runtime_error&) {
    return false;
  }
}

sprites::Atlas MenuLocale::Atlas(const std::string& stem) const {
  auto common = sprites::Load(base_->root, stem);
  if (!overlay_)
    return common;
  try {
    auto local = sprites::Load(overlay_->root, stem);
    if (local.empty())
      return common;
    local.merge(common);
    return local;
  } catch (const std::runtime_error&) {
    return common;
  }
}

const MenuLabels& MenuLocale::Labels() const {
  // 索引和 kMenuLanguages 保持一致，原始 ROM 未提供这些动态文本框的字符串。
  static constexpr MenuLabels kTable[]{
      {"オリジナル", "別音源", "難易度", "ゲームオーバーなし", "ON (練習)",
       "リズムゲームオプション", "ボーカルチェンジ", "非対応", "衣装 / RB",
       "キャラ"},
      {"原唱", "替代音轨", "难度", "不切歌模式", "开（练习）", "节奏游戏选项",
       "更换歌者", "不支持", "服装 / RB", "角色"},
      {"原唱", "替代音軌", "難度", "不失敗", "開（練習）", "節奏遊戲選項",
       "變更演唱", "不支援", "服裝 / RB", "角色"},
      {"Original", "Alternate", "Difficulty", "No fail", "On (practice)",
       "Rhythm game options", "Change vocals", "Unavailable", "Outfit / RB",
       "Cast"},
      {"Original", "Variante", "Difficulté", "Sans échec", "Oui (entraînement)",
       "Options du jeu de rythme", "Changer la voix", "Indisponible",
       "Tenue / RB", "Rôle"},
      {"Original", "Alternative", "Schwierigkeit", "Kein Fehlschlag",
       "An (Übung)", "Rhythmusspiel-Optionen", "Gesang wechseln",
       "Nicht verfügbar", "Kostüm / RB", "Rolle"},
      {"Originale", "Variante", "Difficoltà", "Senza sconfitta", "Sì (pratica)",
       "Opzioni gioco ritmico", "Cambia voce", "Non disponibile", "Abito / RB",
       "Ruolo"},
      {"원곡", "대체 음원", "난이도", "게임 오버 없음", "켜짐 (연습)",
       "리듬 게임 옵션", "보컬 변경", "지원 안 함", "의상 / RB", "캐릭터"},
      {"Original", "Alternativa", "Dificultad", "Sin fallos", "Sí (práctica)",
       "Opciones de ritmo", "Cambiar voz", "No disponible", "Traje / RB",
       "Elenco"},
  };
  static_assert(std::size(kTable) == kMenuLanguages.size());
  for (std::size_t i = 0; i < kMenuLanguages.size(); ++i)
    if (kMenuLanguages[i].code == active_)
      return kTable[i];
  return kTable[0];
}
}  // namespace anydiva
