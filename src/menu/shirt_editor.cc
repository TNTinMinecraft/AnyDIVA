#include "menu/shirt_editor.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <deque>
#include <map>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <imgui.h>

#include "actors/costume.h"
#include "actors/shirt.h"
#include "menu/custom_preview.h"
#include "menu/menu_locale.h"
#include "pipeline/render.h"
#include "resources/rom.h"
#include "sprites/sprites.h"

namespace anydiva {
namespace {
constexpr ImU32 kInk = IM_COL32(29, 49, 73, 255);
constexpr ImU32 kCyan = IM_COL32(0, 192, 198, 255);
constexpr ImU32 kBlue = IM_COL32(11, 99, 221, 255);
constexpr ImU32 kWhite = IM_COL32(255, 255, 255, 255);
constexpr int kRadius[]{2, 5, 10, 17};
constexpr const char* kTools[]{"pen", "eraser", "bucket", "color_frame"};
constexpr const char* kSizes[]{"xs", "s", "m", "l"};
constexpr ShirtPixel kPalette[]{
    {229, 25, 48, 255},   {255, 109, 32, 255},  {255, 202, 25, 255},
    {220, 242, 56, 255},  {91, 205, 61, 255},   {26, 175, 99, 255},
    {10, 202, 183, 255},  {21, 174, 238, 255},  {25, 96, 232, 255},
    {112, 71, 216, 255},  {197, 50, 203, 255},  {247, 95, 162, 255},
    {255, 195, 191, 255}, {255, 222, 167, 255}, {248, 242, 166, 255},
    {186, 238, 171, 255}, {154, 243, 235, 255}, {181, 208, 255, 255},
    {255, 255, 255, 255}, {197, 206, 214, 255}, {123, 143, 161, 255},
    {68, 86, 111, 255},   {46, 35, 69, 255},    {12, 15, 22, 255}};

enum class Dialog { kNone, kSave, kReset, kExit, kColor, kPreview };
enum class Tool { kPen, kEraser, kBucket };

// 仅补齐缺图时的按钮、快捷键和实际草稿状态。正反面、左栏和确认按钮优先使用
// 当前语言 SPR 内已经排好字的图块，不能在日文底图上再叠文字。
struct EditorText {
  const char* actions[3];
  const char* tools[4];
  const char *front, *back, *cancel, *ok, *leave, *save_exit, *discard;
  const char *ask_save, *ask_reset, *ask_exit;
  const char *saved, *error, *loading, *failed;
  const char *help, *view_help, *map_help;
};

const EditorText& Labels(std::string_view language) {
  static constexpr EditorText kText[] = {
      {{"保存", "リセット", "プレビュー"},
       {"ペン", "消しゴム", "塗りつぶし", "色"},
       "表面",
       "裏面",
       "キャンセル",
       "決定",
       "戻る",
       "保存して終了",
       "保存せずに終了",
       "両面を保存しますか？",
       "この面をクリアしますか？",
       "Tシャツ編集を終了しますか？",
       "保存しました",
       "保存に失敗しました。下書きは残っています",
       "読み込み中…",
       "プレビューできません",
       "B ペン   E 消しゴム   G 塗りつぶし   C 色   1–4 太さ   Tab 表裏   Z 戻す   Y やり直し   S 保存   P プレビュー",
       "← → 回転    ↑ ↓ ズーム    Tab 表裏    Esc 戻る",
       "ホイール / +/- 拡大縮小    矢印 / 中ドラッグ 移動    0 等倍"},
      {{"保存", "重置", "预览"},
       {"画笔", "橡皮", "填充", "颜色"},
       "正面",
       "背面",
       "取消",
       "确定",
       "返回",
       "保存后结束",
       "不保存并结束",
       "保存正反两面的设计？",
       "清空当前面的图案？",
       "结束 T 恤编辑？",
       "图案已保存",
       "保存失败，请检查设计目录写入权限。草稿已保留。",
       "正在准备试穿…",
       "试穿加载失败，请返回画布后重试",
       "B 画笔    E 橡皮    G 填色    C 调色    1–4 粗细    Tab 翻面    Z 撤销    Y 重做    S 保存    P 预览",
       "← → 旋转    ↑ ↓ 缩放    Tab 翻面    Esc 返回",
       "滚轮 / +/- 缩放    方向键 / 中键拖动 平移    0 恢复原大"},
      {{"儲存", "重設", "預覽"},
       {"畫筆", "橡皮擦", "填色", "顏色"},
       "正面",
       "背面",
       "取消",
       "確定",
       "返回",
       "儲存後結束",
       "不儲存並結束",
       "儲存正反兩面的設計？",
       "清空目前這面的圖案？",
       "結束 T 恤編輯？",
       "圖案已儲存",
       "儲存失敗，已保留草稿",
       "正在準備試穿…",
       "試穿載入失敗，請返回重試",
       "B 畫筆   E 橡皮擦   G 填色   C 調色   1–4 粗細   Tab 翻面   Z 復原   Y 重做   S 儲存   P 預覽",
       "← → 旋轉    ↑ ↓ 縮放    Tab 翻面    Esc 返回",
       "滾輪 / +/- 縮放    方向鍵 / 中鍵拖曳 平移    0 原始大小"},
      {{"Save", "Reset", "Preview"},
       {"Pen", "Eraser", "Fill", "Color"},
       "Front",
       "Back",
       "Cancel",
       "OK",
       "Back",
       "Save and exit",
       "Exit without saving",
       "Save both sides?",
       "Clear this side?",
       "Exit the T-shirt editor?",
       "Saved",
       "Save failed. Your draft is still open.",
       "Loading preview…",
       "Preview failed. Go back and try again.",
       "B Pen   E Eraser   G Fill   C Color   1–4 Size   Tab Flip   Z Undo   Y Redo   S Save   P Preview",
       "← → Rotate    ↑ ↓ Zoom    Tab Flip    Esc Back",
       "Wheel / +/- Zoom    Arrows / Middle drag Pan    0 Actual size"},
      {{"Enregistrer", "Réinitialiser", "Aperçu"},
       {"Crayon", "Gomme", "Remplir", "Couleur"},
       "Devant",
       "Dos",
       "Annuler",
       "OK",
       "Retour",
       "Enregistrer et quitter",
       "Quitter sans enregistrer",
       "Enregistrer les deux faces ?",
       "Effacer cette face ?",
       "Quitter l’éditeur de t-shirt ?",
       "Enregistré",
       "Échec de l’enregistrement. Brouillon conservé.",
       "Chargement…",
       "Aperçu indisponible",
       "B Crayon   E Gomme   G Remplir   C Couleur   1–4 Taille   Tab Retourner   Z Annuler   Y Rétablir   S Enregistrer   P Aperçu",
       "← → Tourner    ↑ ↓ Zoom    Tab Retourner    Esc Retour",
       "Molette / +/- Zoom    Flèches / Clic central Déplacer    0 Taille réelle"},
      {{"Speichern", "Zurücksetzen", "Vorschau"},
       {"Stift", "Radierer", "Füllen", "Farbe"},
       "Vorne",
       "Hinten",
       "Abbrechen",
       "OK",
       "Zurück",
       "Speichern und beenden",
       "Ohne Speichern beenden",
       "Beide Seiten speichern?",
       "Diese Seite löschen?",
       "T-Shirt-Editor beenden?",
       "Gespeichert",
       "Speichern fehlgeschlagen. Entwurf bleibt offen.",
       "Laden…",
       "Vorschau nicht verfügbar",
       "B Stift   E Radierer   G Füllen   C Farbe   1–4 Größe   Tab Wenden   Z Zurück   Y Wiederholen   S Speichern   P Vorschau",
       "← → Drehen    ↑ ↓ Zoom    Tab Wenden    Esc Zurück",
       "Mausrad / +/- Zoom    Pfeile / Mittlere Maustaste Verschieben    0 Originalgröße"},
      {{"Salva", "Ripristina", "Anteprima"},
       {"Penna", "Gomma", "Riempi", "Colore"},
       "Fronte",
       "Retro",
       "Annulla",
       "OK",
       "Indietro",
       "Salva ed esci",
       "Esci senza salvare",
       "Salvare entrambi i lati?",
       "Cancellare questo lato?",
       "Uscire dall’editor di magliette?",
       "Salvato",
       "Salvataggio non riuscito. Bozza mantenuta.",
       "Caricamento…",
       "Anteprima non disponibile",
       "B Penna   E Gomma   G Riempi   C Colore   1–4 Misura   Tab Gira   Z Annulla   Y Ripeti   S Salva   P Anteprima",
       "← → Ruota    ↑ ↓ Zoom    Tab Gira    Esc Indietro",
       "Rotella / +/- Zoom    Frecce / Tasto centrale Sposta    0 Dimensioni originali"},
      {{"저장", "초기화", "미리 보기"},
       {"펜", "지우개", "채우기", "색상"},
       "앞면",
       "뒷면",
       "취소",
       "확인",
       "뒤로",
       "저장 후 종료",
       "저장하지 않고 종료",
       "양면을 저장할까요?",
       "이 면을 지울까요?",
       "티셔츠 편집을 종료할까요?",
       "저장했습니다",
       "저장하지 못했습니다. 초안은 유지됩니다.",
       "불러오는 중…",
       "미리 보기에 실패했습니다",
       "B 펜   E 지우개   G 채우기   C 색상   1–4 굵기   Tab 뒤집기   Z 실행 취소   Y 다시 실행   S 저장   P 미리 보기",
       "← → 회전    ↑ ↓ 확대 및 축소    Tab 뒤집기    Esc 뒤로",
       "휠 / +/- 확대 및 축소    방향키 / 휠 드래그 이동    0 원본 크기"},
      {{"Guardar", "Restablecer", "Vista previa"},
       {"Lápiz", "Goma", "Rellenar", "Color"},
       "Anverso",
       "Reverso",
       "Cancelar",
       "Aceptar",
       "Volver",
       "Guardar y salir",
       "Salir sin guardar",
       "¿Guardar ambos lados?",
       "¿Borrar este lado?",
       "¿Salir del editor de camisetas?",
       "Guardado",
       "Error al guardar. Se conserva el borrador.",
       "Cargando…",
       "Vista previa no disponible",
       "B Lápiz   E Goma   G Rellenar   C Color   1–4 Tamaño   Tab Girar   Z Deshacer   Y Rehacer   S Guardar   P Vista previa",
       "← → Rotar    ↑ ↓ Zoom    Tab Girar    Esc Volver",
       "Rueda / +/- Zoom    Flechas / Botón central Mover    0 Tamaño original"},
  };
  static_assert(std::size(kText) == kMenuLanguages.size());
  for (std::size_t i = 0; i < kMenuLanguages.size(); ++i)
    if (kMenuLanguages[i].code == language)
      return kText[i];
  return kText[0];
}

struct Box {
  float x, y, w, h;

  bool Contains(ImVec2 point) const {
    return point.x >= x && point.x < x + w && point.y >= y && point.y < y + h;
  }
};

// 原版 GPU 第 12987 帧的图层使用 1920×1080 设计坐标。按同一变换反解鼠标，
// 宽屏黑边不能成为可点击区域，也不会改变画笔大小。
struct Canvas {
  ImDrawList* draw = ImGui::GetForegroundDrawList();
  ImGuiIO& io = ImGui::GetIO();
  float scale = std::max(
      .01f, std::min(io.DisplaySize.x / 1920.f, io.DisplaySize.y / 1080.f));
  ImVec2 origin{(io.DisplaySize.x - 1920 * scale) * .5f,
                (io.DisplaySize.y - 1080 * scale) * .5f};
  ImVec2 pointer{(io.MousePos.x - origin.x) / scale,
                 (io.MousePos.y - origin.y) / scale};
  bool click = ImGui::IsMouseClicked(ImGuiMouseButton_Left);
  bool gpu = io.BackendRendererName != nullptr;

  ImVec2 Point(float x, float y) const {
    return {origin.x + scale * x, origin.y + scale * y};
  }

  void Fill(Box r, ImU32 color, float rounding = 0) {
    draw->AddRectFilled(Point(r.x, r.y), Point(r.x + r.w, r.y + r.h), color,
                        rounding * scale);
  }

  void Image(Box r, ImTextureID image) {
    if (image)
      draw->AddImage(image, Point(r.x, r.y), Point(r.x + r.w, r.y + r.h));
  }

  // 自动缩放长标题，控件命中仍使用完整原始图块。
  void Label(Box r, const std::string& text, float size, ImU32 color = kInk) {
    auto* font = ImGui::GetFont();
    auto w = ImGui::CalcTextSize(text.c_str()).x / ImGui::GetFontSize();
    size = std::min(size, (r.w - 6) / std::max(.1f, w));
    draw->AddText(font, size * scale,
                  Point(r.x + (r.w - w * size) * .5f, r.y + (r.h - size) * .5f),
                  color, text.c_str());
  }

  bool Button(Box r, const std::string& text, bool active = false,
              float size = 34) {
    bool hover = r.Contains(pointer);
    Fill(r, active ? kCyan : hover ? IM_COL32(206, 248, 255, 255) : kWhite, 9);
    Label(r, text, size, active ? kWhite : kInk);
    return hover && click;
  }
};

ImU32 Color(ShirtPixel color) {
  return IM_COL32(color[0], color[1], color[2], 255);
}

struct History {
  int side;
  ShirtDesign::Side pixels;
  std::uint64_t revision;
};

// 缩放与滚动只改变观察窗口。中心坐标按衣服的宽高归一化，因此调整窗口尺寸、
// 翻面或重绘预览不会改变存档中的 512×512 像素，也不会生成撤销记录。
struct SheetView {
  // 原图的 screen_ratio 以百分比显示，档位与步长按桌面滚轮操作选取。
  static constexpr std::array kPercent{100, 125, 150, 200, 250,
                                       300, 400, 600, 800};
  int level{};
  ImVec2 center{.5f, .5f};
  float wheel{};
  bool dragging{}, locating{};

  static Box Paper(int side) {
    return side ? Box{519, 104, 818, 808} : Box{503, 99, 849, 818};
  }

  static Box Map(int side) {
    return side ? Box{68, 72, 296, 291} : Box{63, 72, 303, 291};
  }

  float Ratio() const { return kPercent[level] * .01f; }

  // 编辑区和小地图互为逆变换。缩放后仍按完整布料的坐标命中原版遮罩。
  Box Project(Box window) const {
    const float w = window.w * Ratio(), h = window.h * Ratio();
    return {window.x + .5f * window.w - center.x * w,
            window.y + .5f * window.h - center.y * h, w, h};
  }

  Box Visible(Box window) const {
    const float w = window.w / Ratio(), h = window.h / Ratio();
    return {window.x + center.x * window.w - .5f * w,
            window.y + center.y * window.h - .5f * h, w, h};
  }

  void Move(float x, float y) {
    const float edge = .5f / Ratio();
    center.x = std::clamp(x, edge, 1.f - edge);
    center.y = std::clamp(y, edge, 1.f - edge);
  }

  // 鼠标滚动时让指针下的像素保持原位，只有靠近布料边沿时才限制可见范围。
  void Zoom(int delta, float anchor_x = .5f, float anchor_y = .5f) {
    const float old = 1.f / Ratio();
    level = std::clamp(level + delta, 0, int(kPercent.size()) - 1);
    const float shift = old - 1.f / Ratio();
    Move(center.x + (anchor_x - .5f) * shift,
         center.y + (anchor_y - .5f) * shift);
    dragging = locating = false;
  }

  // 小地图按下可定位，鼠标中键可在放大后的布料上拖动。拖动中不得产生笔迹。
  bool Navigate(const Canvas& ui, int side) {
    const Box paper = Paper(side), map = Map(side);
    bool changed = false;
    if (paper.Contains(ui.pointer) && std::isfinite(ui.io.MouseWheel) &&
        ui.io.MouseWheel != 0) {
      wheel = std::clamp(wheel + ui.io.MouseWheel, -10.f, 10.f);
      int steps = int(wheel);
      wheel -= steps;
      if (steps) {
        Zoom(steps, (ui.pointer.x - paper.x) / paper.w,
             (ui.pointer.y - paper.y) / paper.h);
        changed = true;
      }
    }
    if (ui.click && map.Contains(ui.pointer))
      locating = true;
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Middle) &&
        paper.Contains(ui.pointer))
      dragging = true;
    if (!ImGui::IsMouseDown(ImGuiMouseButton_Left))
      locating = false;
    if (!ImGui::IsMouseDown(ImGuiMouseButton_Middle))
      dragging = false;
    if (locating)
      Move((ui.pointer.x - map.x) / map.w, (ui.pointer.y - map.y) / map.h);
    else if (dragging) {
      const auto delta = ui.io.MouseDelta;
      Move(center.x - delta.x / (ui.scale * paper.w * Ratio()),
           center.y - delta.y / (ui.scale * paper.h * Ratio()));
      ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
    }
    return changed || locating || dragging;
  }
};
}  // namespace

struct ShirtEditor::State {
  const Rom* rom{};
  const MenuLocale* locale{};
  std::string_view language = "ja";
  const EditorText* labels = &Labels("ja");
  std::string outfit;
  std::vector<std::string> fitting;
  std::size_t model{};
  SheetView view;
  int slot{}, side{}, brush = 1, palette{}, answer{}, turn{}, zoom = 1;
  bool toon{}, stroke{}, connected{}, erasing{}, refresh = true;
  bool exit_application{};
  // 编辑分支独立编号，撤销后重画不能与旧的保存点重号。
  std::uint64_t revision{}, saved_revision{}, next_revision{};
  int last_x{}, last_y{};
  Tool tool = Tool::kPen;
  Dialog dialog = Dialog::kNone;
  ShirtPixel color = kPalette[0], candidate{};
  ShirtDesign design;
  std::deque<History> undo, redo;
  bool save_failed{};
  double hide_at{};
  sprites::Atlas atlas, translated;
  std::map<std::string, Texture> art;
  std::array<std::vector<std::uint8_t>, 2> masks;
  Texture paper;
  std::shared_ptr<const ShirtDesign> snapshot;
  CustomPreview preview;
  bool preview_rendered{};

  // 从原始图集读取正反两面的可绘区域，丢弃左右袖口以外、领口处的笔迹。
  State(const std::filesystem::path& root, int index)
      : slot(index),
        design(LoadShirt(index)),
        atlas(sprites::Load(root, "nswgam_tshirtsedit")) {
    for (int face = 0; face < 2; ++face) {
      auto image =
          atlas.at(face ? "tshirts_guide_back_msk" : "tshirts_guide_front_msk")
              .Decode();
      auto& mask = masks[face];
      mask.resize(kShirtSize * kShirtSize);
      for (int y = 0; y < kShirtSize; ++y)
        for (int x = 0; x < kShirtSize; ++x) {
          const int i = y * image.height / kShirtSize * image.width +
                        x * image.width / kShirtSize;
          mask[y * kShirtSize + x] = image.rgba.at(i * 4 + 3);
        }
    }
  }

  // 帧首检查菜单是否热切换语言。替换的仅是文字和工具图，两个画布与历史仍归本次编辑。
  void SyncLanguage() {
    if (!locale || language == locale->Language())
      return;
    language = locale->Language();
    labels = &Labels(language);
    art.clear();
    translated.clear();
    if (language != "ja") {
      try {
        translated = sprites::Load(locale->Root(), "nswgam_tshirtsedit");
      } catch (const std::runtime_error&) {
        // 语言包只缺这个 SPR 时，原始画布和工具正常使用，文字走当前语言的后备标签。
      }
    }
  }

  // 首选当前语言图块。仅无字的通用图块可以回退到日文图集，禁止混排双语按钮。
  bool Tile(Canvas& ui, const std::string& name, Box box, bool text = false) {
    if (!ui.gpu)
      return false;
    auto* source = &atlas;
    if (language != "ja" && (text || translated.contains(name)))
      source = &translated;
    auto found = source->find(name);
    if (found == source->end())
      return false;
    auto& texture = art[name];
    if (!texture) {
      try {
        texture.Update(found->second.Decode());
      } catch (const std::runtime_error&) {
        source->erase(found);
        return false;
      }
      if (!texture)
        return false;
    }
    ui.Image(box, texture.Id());
    return true;
  }

  // 一笔产生一步历史，最多保存十六个单面快照。换面、调色及预览不产生撤销记录。
  void Checkpoint() {
    undo.push_back({side, design.sides[side], revision});
    revision = ++next_revision;
    if (undo.size() > 16)
      undo.pop_front();
    redo.clear();
    refresh = true;
  }

  // 所有改变坐标系的操作都要结束本次拖画，避免用上一个观察窗口的端点连线。
  void EndGesture() {
    stroke = connected = false;
    view.dragging = view.locating = false;
  }

  // 历史记录可能属于另一面。先终止拖画，直到下一次按下鼠标才开始新笔画。
  void Restore(std::deque<History>& from, std::deque<History>& to) {
    EndGesture();
    if (from.empty())
      return;
    auto& entry = from.back();
    side = entry.side;
    std::swap(design.sides[side], entry.pixels);
    std::swap(revision, entry.revision);
    to.push_back(std::move(entry));
    from.pop_back();
    refresh = true;
  }

  void ChangeSide() {
    side = 1 - side;
    EndGesture();
    refresh = true;
  }

  // keyhelp_preview_txt 提供切换角色。衣橱里的印花模块按原始模块编号排序，
  // 当前演员保留发型和配件，其他演员使用各自标准造型。选项仅属本次试穿。
  void PrepareFitting() {
    if (fitting.empty()) {
      try {
        const auto wardrobe = LoadWardrobe(*rom);
        std::map<int, std::string> candidates;
        for (const auto& entry : wardrobe) {
          if (entry.first.find(':', 4) == std::string::npos)
            continue;
          auto base = ShirtKey(entry.first, slot);
          int id = CostumeModule(wardrobe, base);
          if (id >= 0)
            candidates.try_emplace(id, ReplaceOutfitBase(outfit, base));
        }
        for (auto& [id, look] : candidates)
          fitting.push_back(std::move(look));
      } catch (const std::runtime_error&) {
        // 缺失其他角色的目录不妨碍当前演员试穿。
      }
    }
    auto active = std::find(fitting.begin(), fitting.end(), outfit);
    model = std::size_t(active - fitting.begin());
    if (active == fitting.end())
      fitting.push_back(outfit);
  }

  void SwitchModel(int step) {
    if (fitting.size() < 2)
      return;
    model = (model + (step < 0 ? fitting.size() - 1 : 1)) % fitting.size();
    preview_rendered = false;
  }

  // 第 13228 帧退出菜单默认光标是“取消”。确认保存前，所有笔迹只属于当前草稿。
  void Ask(Dialog next) {
    // 快照和候选先准备完毕再进入试穿，避免加载失败时留下无效的角色下标。
    if (next == Dialog::kPreview) {
      PrepareFitting();
      snapshot = std::make_shared<const ShirtDesign>(design);
    }
    exit_application = false;
    dialog = next;
    EndGesture();
    answer = dialog == Dialog::kExit ? 2 : 1;
    candidate = color;
    hide_at = 0;
    if (next == Dialog::kPreview) {
      // 上次鼠标退出时可能仍借用旧纹理，新草稿必须等自己的第一次绘制。
      preview_rendered = false;
      // 12785 帧与自定义主页同为正面机位。编辑到背面时也按此机位起步，Tab 可立即翻面。
      turn = zoom = 0;
    }
  }

  // 保存失败时保留草稿和可撤销记录。返回 true 才允许父菜单离开。
  bool Confirm() {
    const auto request = std::exchange(dialog, Dialog::kNone);
    if (request == Dialog::kColor) {
      color = candidate;
      if (tool == Tool::kEraser)
        tool = Tool::kPen;
      return false;
    }
    if (request == Dialog::kExit && answer == 1)
      return true;
    if (answer != 0) {
      exit_application = false;
      return false;
    }
    if (request == Dialog::kReset) {
      Checkpoint();
      std::fill(design.sides[side].begin(), design.sides[side].end(),
                ShirtPixel{});
    } else if (request == Dialog::kExit || request == Dialog::kSave) {
      try {
        SaveShirt(slot, design);
        saved_revision = revision;
        save_failed = false;
        hide_at = ImGui::GetTime() + 2;
        return request == Dialog::kExit;
      } catch (const std::exception&) {
        exit_application = false;
        save_failed = true;
        hide_at = ImGui::GetTime() + 7;
      }
    }
    return false;
  }

  // 所有快捷键先由当前对话框接收，防止一次 Enter 同时保存并穿着。
  bool Key(SDL_Keycode key) {
    const bool accept =
        key == SDLK_RETURN || key == SDLK_KP_ENTER || key == SDLK_SPACE;
    if (dialog == Dialog::kPreview) {
      if (accept || key == SDLK_ESCAPE || key == SDLK_P) {
        preview.Clear();
        snapshot.reset();
        dialog = Dialog::kNone;
      } else if (key == SDLK_Q || key == SDLK_E || key == SDLK_PAGEUP ||
                 key == SDLK_PAGEDOWN)
        SwitchModel(key == SDLK_Q || key == SDLK_PAGEUP ? -1 : 1);
      else if (key == SDLK_TAB || key == SDLK_F)
        turn = (turn + 12) % 24;
      else if (key == SDLK_LEFT || key == SDLK_RIGHT)
        turn = (turn + (key == SDLK_LEFT ? 23 : 1)) % 24;
      else if (key == SDLK_UP || key == SDLK_DOWN)
        zoom = std::clamp(zoom + (key == SDLK_UP ? 1 : -1), 0, 8);
      return false;
    }
    if (dialog != Dialog::kNone) {
      if (key == SDLK_ESCAPE) {
        dialog = Dialog::kNone;
        exit_application = false;
      } else if (accept)
        return Confirm();
      else {
        const int stride = dialog == Dialog::kColor ? 6 : 1;
        int direction = key == SDLK_UP      ? -stride
                        : key == SDLK_DOWN  ? stride
                        : key == SDLK_LEFT  ? -1
                        : key == SDLK_RIGHT ? 1
                                            : 0;
        if (dialog == Dialog::kColor && direction) {
          palette = (palette + 24 + direction) % 24;
          candidate = kPalette[palette];
        } else {
          int count = dialog == Dialog::kExit ? 3 : 2;
          answer = (answer + count + direction) % count;
        }
      }
      return false;
    }
    if (key == SDLK_ESCAPE) {
      if (revision == saved_revision)
        return true;
      Ask(Dialog::kExit);
    } else if (key == SDLK_EQUALS || key == SDLK_PLUS || key == SDLK_KP_PLUS ||
               key == SDLK_MINUS || key == SDLK_KP_MINUS || key == SDLK_0 ||
               key == SDLK_KP_0 || key == SDLK_HOME) {
      EndGesture();
      if (key == SDLK_0 || key == SDLK_KP_0 || key == SDLK_HOME)
        view = {};
      else
        view.Zoom((key == SDLK_MINUS || key == SDLK_KP_MINUS) ? -1 : 1);
    } else if (key == SDLK_UP || key == SDLK_DOWN || key == SDLK_LEFT ||
               key == SDLK_RIGHT) {
      EndGesture();
      const float step = .125f / view.Ratio();
      view.Move(
          view.center.x + step * ((key == SDLK_RIGHT) - (key == SDLK_LEFT)),
          view.center.y + step * ((key == SDLK_DOWN) - (key == SDLK_UP)));
    } else if (key == SDLK_TAB || key == SDLK_F)
      ChangeSide();
    else if (key == SDLK_S)
      Ask(Dialog::kSave);
    else if (key == SDLK_DELETE || key == SDLK_R)
      Ask(Dialog::kReset);
    else if (key == SDLK_P && rom)
      Ask(Dialog::kPreview);
    else if (key == SDLK_C)
      Ask(Dialog::kColor);
    else if (key == SDLK_B)
      tool = Tool::kPen;
    else if (key == SDLK_E)
      tool = Tool::kEraser;
    else if (key == SDLK_G)
      tool = Tool::kBucket;
    else if (key == SDLK_Z || key == SDLK_BACKSPACE)
      Restore(undo, redo);
    else if (key == SDLK_Y)
      Restore(redo, undo);
    else if (key >= SDLK_1 && key <= SDLK_4)
      brush = key - SDLK_1;
    return false;
  }

  // 编辑区与实际材质采用同一画布。越界后重新入画时从新位置起笔，避免跨整件衣服连线。
  void Paint(Canvas& ui, Box box, bool navigating) {
    bool inside = !navigating && SheetView::Paper(side).Contains(ui.pointer) &&
                  box.Contains(ui.pointer) && dialog == Dialog::kNone;
    int x = 0, y = 0;
    if (inside) {
      x = std::clamp(int((ui.pointer.x - box.x) * kShirtSize / box.w), 0,
                     kShirtSize - 1);
      y = std::clamp(int((ui.pointer.y - box.y) * kShirtSize / box.h), 0,
                     kShirtSize - 1);
      inside = masks[side][y * kShirtSize + x] >= 128;
    }
    bool right = ImGui::IsMouseClicked(ImGuiMouseButton_Right);
    bool begin = inside && (ui.click || right);
    if (begin) {
      Checkpoint();
      erasing = right || tool == Tool::kEraser;
      stroke = tool != Tool::kBucket || erasing;
      connected = false;
      if (!stroke)
        design.Fill(side, x, y, color, masks[side]);
    }
    if (!ImGui::IsMouseDown(erasing ? ImGuiMouseButton_Right
                                    : ImGuiMouseButton_Left) &&
        !(erasing && tool == Tool::kEraser &&
          ImGui::IsMouseDown(ImGuiMouseButton_Left)))
      stroke = false;
    if (inside && stroke) {
      design.Stroke(side, connected ? last_x : x, connected ? last_y : y, x, y,
                    kRadius[brush], erasing ? ShirtPixel{} : color);
      last_x = x;
      last_y = y;
      refresh = true;
    }
    connected = inside && stroke;
    if (refresh) {
      auto& data = design.sides[side];
      for (size_t i = 0; i < data.size(); ++i)
        if (masks[side][i] < 128)
          data[i] = {};
      if (ui.gpu)
        paper.Update(kShirtSize, kShirtSize, data.front().data());
      refresh = false;
    }
    if (paper)
      ui.Image(box, paper.Id());
    if (inside) {
      ui.draw->AddCircle(
          ui.io.MousePos,
          std::max(2.f, kRadius[brush] * ui.scale * box.w / kShirtSize), kInk,
          32, 1.3f);
      ImGui::SetMouseCursor(ImGuiMouseCursor_None);
      auto name = tool == Tool::kBucket   ? "cursor_bucket"
                  : tool == Tool::kEraser ? "cursor_eraser"
                                          : "cursor_pen";
      Tile(ui, name, {ui.pointer.x, ui.pointer.y - 60, 62, 62});
    }
  }

  // 工具与粗细列直接使用原始 SPR 图块。调色器显示当前笔色，鼠标右键临时切换橡皮。
  void Tools(Canvas& ui) {
    for (int i = 0; i < 4; ++i) {
      Box left{1466, 75.f + i * 232, 187, 186}, right{1702, left.y, 187, 186};
      auto button = [&](Box r, const char* key, bool active,
                        const char* fallback) {
        bool hover = r.Contains(ui.pointer) && dialog == Dialog::kNone;
        if (!Tile(ui,
                  std::string("tool_") + key +
                      ((active || hover) ? "_on" : "_off"),
                  r))
          ui.Button(r, fallback, active);
        if (hover && ui.click)
          return true;
        return false;
      };
      constexpr const char* weights[]{"XS", "S", "M", "L"};
      if (button(left, kTools[i], i == int(tool), labels->tools[i])) {
        if (i == 3)
          Ask(Dialog::kColor);
        else
          tool = Tool(i);
      }
      if (button(right, kSizes[i], i == brush, weights[i]))
        brush = i;
      if (i == 3)
        ui.Fill({left.x + 19, left.y + 19, 149, 148}, Color(color), 4);
    }
  }

  // 色板使用 24 个快捷色，三个滑块可精确定义任意 RGB，取消时保留上次确认值。
  void Palette(Canvas& ui) {
    ui.Fill({0, 0, 1920, 1080}, IM_COL32(0, 29, 60, 184));
    ui.Fill({302, 112, 1316, 848}, IM_COL32(225, 249, 251, 255), 18);
    ui.Label({348, 130, 1224, 90}, labels->tools[3], 44);
    for (int i = 0; i < 24; ++i) {
      Box r{366.f + 129 * (i % 6), 252.f + 121 * (i / 6), 104, 103};
      if (i == palette)
        ui.Fill({r.x - 8, r.y - 8, r.w + 16, r.h + 16}, kBlue, 8);
      ui.Fill(r, Color(kPalette[i]), 5);
      if (r.Contains(ui.pointer) && ui.click) {
        palette = i;
        candidate = kPalette[i];
      }
    }
    ui.Fill({1200, 251, 336, 185}, Color(candidate), 8);
    for (int i = 0; i < 3; ++i) {
      Box track{1252, 486.f + 78 * i, 275, 39};
      ui.Label({1185, track.y, 55, 39}, std::string(1, "RGB"[i]), 28);
      if (track.Contains(ui.pointer) &&
          ImGui::IsMouseDown(ImGuiMouseButton_Left))
        candidate[i] = std::uint8_t(
            std::clamp(int(256 * (ui.pointer.x - track.x) / track.w), 0, 255));
      ui.Fill(track, IM_COL32(171, 201, 218, 255), 7);
      ui.Fill({track.x, track.y, track.w * candidate[i] / 255.f, track.h},
              kBlue, 7);
      ui.Label(track, std::to_string(candidate[i]), 26, kWhite);
    }
    if (ui.Button({504, 789, 424, 102}, std::string(labels->ok) + "    Enter",
                  true))
      Confirm();
    if (ui.Button({994, 789, 424, 102},
                  std::string(labels->cancel) + "    Esc"))
      dialog = Dialog::kNone;
  }

  // 第 13228 帧的确认行。只有明确选择“不保存并结束”才会丢弃未保存的设计。
  bool Prompt(Canvas& ui) {
    ui.Fill({0, 0, 1920, 1080}, IM_COL32(0, 44, 47, 158));
    ui.Fill({0, 170, 1920, 660}, IM_COL32(4, 45, 54, 151));
    const bool closing = dialog == Dialog::kExit;
    const bool reset = dialog == Dialog::kReset;
    // 原版重置提示声称不可恢复。本编辑器支持撤销且仅清空当前面，保留准确的本地提示。
    if (reset || !Tile(ui, closing ? "endmenu_tx" : "optionmenu_save_tx",
                       closing ? Box{-401.5f, 174, 2723, 651}
                               : Box{-401.5f, 204, 2723, 591},
                       true))
      ui.Label({456, 216, 1008, 104},
               closing ? labels->ask_exit
               : reset ? labels->ask_reset
                       : labels->ask_save,
               44, kWhite);
    const char* text[]{
        closing ? labels->save_exit : labels->actions[reset ? 1 : 0],
        closing ? labels->discard : labels->cancel, labels->cancel};
    const char* buttons[]{closing ? "endmenu_save"
                          : reset ? "optionmenu_reset"
                                  : "optionmenu_save",
                          closing ? "endmenu_dont_save" : "optionmenu_cansel",
                          "endmenu_cancel"};
    int count = closing ? 3 : 2;
    for (int i = 0; i < count; ++i) {
      Box r{522, 381.f + i * 141, 876, 99};
      bool hover = r.Contains(ui.pointer);
      if (hover && (ui.io.MouseDelta.x || ui.io.MouseDelta.y))
        answer = i;
      bool active = answer == i;
      Box area = active ? Box{r.x - 8, r.y - 7, 892, 113} : r;
      if (!Tile(ui, std::string(buttons[i]) + (active ? "_on" : "_off"), area,
                true)) {
        ui.Fill(r, active ? kCyan : kWhite, 10);
        ui.Label(r, text[i], 41, active ? kWhite : kInk);
      }
      if (hover && ui.click) {
        answer = i;
        return Confirm();
      }
    }
    return false;
  }

  // 编辑器预览通过原有后台模型装载及 bgfx 画面渲染；快照不会向存档或已穿着演员泄漏。
  void Preview(Canvas& ui) {
    if (fitting.size() > 1) {
      if (ui.Button({32, 1016, 94, 55}, "< Q", false, 27))
        SwitchModel(-1);
      if (ui.Button({238, 1016, 94, 55}, "E >", false, 27))
        SwitchModel(1);
      ui.Label({126, 1016, 112, 55}, fitting[model].substr(0, 3), 28, kWhite);
    }
    auto texture = preview.Draw(*rom, fitting[model], toon, ImGui::GetTime(),
                                turn, zoom, snapshot);
    preview_rendered = texture != 0;
    if (texture) {
      // 复用自定义主页的待机画幅与背景，脚部由底栏裁切，宽高比匹配预览目标。
      constexpr float kHeight = 1120;
      auto a = ui.Point(960 - kHeight / 3, 690 - kHeight / 2);
      auto b = ui.Point(960 + kHeight / 3, 690 + kHeight / 2);
      const bool flip = bgfx::getCaps()->originBottomLeft;
      ui.draw->PushClipRect(ui.Point(0, 0), ui.Point(1920, 1007), true);
      ui.draw->AddImage(texture, a, b, {0, flip ? 1.f : 0.f},
                        {1, flip ? 0.f : 1.f});
      ui.draw->PopClipRect();
    } else {
      ui.Label({565, 468, 790, 106},
               preview.Failed() ? labels->failed : labels->loading, 39, kWhite);
    }
    ui.Label({345, 1010, 1285, 66}, labels->view_help, 32, kWhite);
    // 绘制后不立刻清除纹理，当前 ImGui 命令仍引用预览目标。
    if (ui.Button({1645, 1017, 256, 53}, labels->leave, true, 28) ||
        ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
      dialog = Dialog::kNone;
      snapshot.reset();
    }
  }

  // 缩放和滚动只变换纸面与笔迹。画布边缘裁切在变换前的矩形内，工具和导航不受影响。
  void DrawSheet(Canvas& ui) {
    const Box paper = SheetView::Paper(side);
    const bool navigating = dialog == Dialog::kNone && view.Navigate(ui, side);
    if (navigating)
      stroke = connected = false;
    const auto canvas = view.Project(paper);
    ui.draw->PushClipRect(ui.Point(paper.x, paper.y),
                          ui.Point(paper.x + paper.w, paper.y + paper.h), true);
    Tile(ui, side ? "tshirts_guide_back" : "tshirts_guide_front", canvas);
    Paint(ui, canvas, navigating);
    Tile(ui, side ? "tshirts_guide_back_line" : "tshirts_guide_front_line",
         canvas);
    ui.draw->PopClipRect();
    if (!view.level)
      return;
    // 原始 scroll_width / height 只给一条滚动条，长度由当前视野占比决定。
    const auto visible = view.Visible(paper);
    auto scroll = [&](const char* name, Box r) {
      if (!Tile(ui, name, r))
        ui.Fill(r, IM_COL32(218, 218, 218, 255), 4);
    };
    scroll("scroll_width", {visible.x, paper.y + paper.h + 12, visible.w, 11});
    scroll("scroll_height", {paper.x + paper.w + 12, visible.y, 11, visible.h});
  }

  // 第 12987 帧左侧导航图。位置来自 tshirtsedit 的 166–175 行 AET 稳定段，
  // 格纹底板使用六成缩放，正反缩略图与笔迹共同使用对应原图的实际矩形。
  void Navigator(Canvas& ui) {
    if (!Tile(ui, "navigator_bg", {24, 32, 379, 477}))
      ui.Fill({24, 32, 379, 477}, IM_COL32(231, 237, 240, 255), 8);
    const Box map = SheetView::Map(side);
    if (!Tile(ui, side ? "navigator_back" : "navigator_front", map))
      ui.Fill(map, kWhite);
    if (paper)
      ui.Image(map, paper.Id());
    ui.Label({37, 370, 66, 34},
             std::string(1, char('A' + slot)) +
                 (revision != saved_revision ? " *" : ""),
             25);
    if (view.level) {
      // navigator_active_cursor 是实心红图，原版用遮罩取边。直接按可见范围画轮廓，
      // 避免不同倍率下的遮罩缩放把细小笔迹完全盖住。
      const auto frame = view.Visible(map);
      ui.draw->AddRect(ui.Point(frame.x, frame.y),
                       ui.Point(frame.x + frame.w, frame.y + frame.h),
                       IM_COL32(230, 33, 54, 255), 0, 0,
                       std::max(1.f, ui.scale * 3));
    }
    if (ui.Button({146, 365, 52, 43}, "-", false, 29)) {
      EndGesture();
      view.Zoom(-1);
    }
    if (ui.Button({204, 365, 119, 43},
                  std::to_string(SheetView::kPercent[view.level]) + "%", false,
                  25)) {
      EndGesture();
      view = {};
    }
    if (ui.Button({329, 365, 52, 43}, "+", false, 29)) {
      EndGesture();
      view.Zoom(1);
    }
    if (dialog == Dialog::kNone &&
        (view.level || Box{24, 32, 379, 380}.Contains(ui.pointer)))
      ui.Label({448, 944, 960, 34}, labels->map_help, 24);
    const bool artwork = Tile(ui, side ? "revers_btn_back" : "revers_btn_front",
                              {38, 414, 354, 88}, true);
    for (int i = 0; i < 2; ++i) {
      Box r{38.f + i * 177, 414, 177, 88};
      if (!artwork)
        ui.Button(r, i ? labels->back : labels->front, i == side, 32);
      if (ui.click && i != side && r.Contains(ui.pointer))
        ChangeSide();
    }
  }

  // 以原始机位的导航图、正反面开关和两列工具排版。画布只在笔迹变动时上传。
  bool Draw() {
    preview.CollectCancelled();
    Canvas ui;
    SyncLanguage();
    if (dialog == Dialog::kPreview && rom) {
      ui.Fill({0, 1007, 1920, 73}, IM_COL32(70, 23, 73, 230));
      Preview(ui);
      return false;
    }
    ui.Fill({0, 0, 1920, 1080}, IM_COL32(41, 193, 201, 255));
    Tile(ui, "tshirts_bg", {0, 0, 1920, 1080});
    ui.Fill({0, 1007, 1920, 73}, IM_COL32(70, 23, 73, 230));
    if (!snapshot)
      preview.Clear();
    const auto original = dialog;
    bool enabled = dialog == Dialog::kNone;
    if (!enabled)
      ui.click = false;
    ui.Fill({425, 32, 1006, 952}, kWhite, 5);
    Tile(ui, "bg", {425, 32, 1006, 952});
    DrawSheet(ui);

    Navigator(ui);
    const char* icons[]{"save", "reset", "preview"};
    constexpr Dialog action[]{Dialog::kSave, Dialog::kReset, Dialog::kPreview};
    for (int i = 0; i < 3; ++i) {
      Box r{20, 546.f + i * 152, 380, 125};
      bool hover = enabled && r.Contains(ui.pointer);
      if (!Tile(ui,
                std::string("leftbtn_") + icons[i] + (hover ? "_on" : "_off"),
                r, true)) {
        ui.Fill(r, hover ? kCyan : kWhite, 12);
        ui.Label(r, labels->actions[i], 44, hover ? kWhite : kInk);
      }
      if (hover && ui.click && (i != 2 || rom))
        Ask(action[i]);
    }
    Tools(ui);
    ui.Label({16, 1015, 1655, 55}, labels->help, 30, kWhite);
    if (ui.Button({1696, 1017, 206, 53}, std::string("Esc ") + labels->leave,
                  false, 26))
      return Key(SDLK_ESCAPE);
    if (ImGui::GetTime() < hide_at) {
      Box note{563, 889, 726, 65};
      ui.Fill(note, IM_COL32(6, 43, 73, 224), 11);
      ui.Label(note, save_failed ? labels->error : labels->saved, 29, kWhite);
    }
    // 打开对话框的点击不能同时选中它的第一行。
    if (original != Dialog::kNone) {
      ui.click = ImGui::IsMouseClicked(ImGuiMouseButton_Left);
      if (dialog == Dialog::kColor)
        Palette(ui);
      else if (Prompt(ui))
        return true;
    }
    return false;
  }
};

ShirtEditor::ShirtEditor() = default;
ShirtEditor::~ShirtEditor() = default;

void ShirtEditor::Open(const std::filesystem::path& rom, int slot) {
  state_ = std::make_unique<State>(rom, slot);
}

void ShirtEditor::Open(const Rom& rom, std::string_view outfit, bool toon,
                       const MenuLocale* locale) {
  auto fresh = std::make_unique<State>(rom.root, ShirtSlot(outfit));
  fresh->rom = &rom;
  fresh->locale = locale;
  fresh->outfit = outfit;
  fresh->toon = toon;
  state_ = std::move(fresh);
}

bool ShirtEditor::Key(SDL_Keycode key) {
  return !state_ || state_->Key(key);
}

bool ShirtEditor::RequestExit() {
  if (!state_)
    return false;
  auto& draft = *state_;
  draft.EndGesture();
  if (draft.revision == draft.saved_revision)
    return false;
  if (draft.dialog == Dialog::kPreview)
    draft.Key(SDLK_ESCAPE);
  draft.Ask(Dialog::kExit);
  draft.exit_application = true;
  return true;
}

bool ShirtEditor::ExitingApplication() const {
  return state_ && state_->exit_application;
}

bool ShirtEditor::Draw() {
  return !state_ || state_->Draw();
}

bool ShirtEditor::PreviewReady() const {
  return !state_ || state_->dialog != Dialog::kPreview ||
         (state_->preview_rendered && state_->preview.Ready());
}

std::string_view ShirtEditor::PreviewOutfit() const {
  if (!state_ || state_->dialog != Dialog::kPreview)
    return {};
  return state_->fitting.at(state_->model);
}

void ShirtEditor::Clear() {
  state_.reset();
}
}  // namespace anydiva
