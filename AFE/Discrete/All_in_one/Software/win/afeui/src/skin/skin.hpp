// skin.hpp - the two skins of the UI (SOFTWARE_PLAN.md 6.2): "Windows 3.11" and "modern".
// A skin is a palette + ImGui style + fonts + a few custom widgets (bevelled buttons,
// cross checkboxes, group boxes, MDI window chrome, icons).  Every window of the program
// draws through these, so changing the skin at run time is one call to apply().
//
// The 3.11 skin works at integer scales only (1, 2, 3): metrics are whole pixels, fonts
// are rendered monochrome and hinted (FreeType), anti-aliasing is off.
#pragma once
#include <string>

#include "imgui.h"
#include "imgui_internal.h"

namespace afeui::skin {

enum class Kind { Win311, Modern };

struct Palette {
    ImU32 face, light, shadow, dark, window, text, text_disabled, title_active, title_active_text, title_inactive,
        title_inactive_text, workspace, highlight, highlight_text, frame, accent_ok, accent_warn, accent_bad;
};

struct Fonts {
    ImFont* ui = nullptr;      // body text
    ImFont* bold = nullptr;    // titles, menus (3.11: everything)
    ImFont* mono = nullptr;    // hex, console, log
};

Kind kind();
int scale();
const Palette& pal();
const Fonts& fonts();
std::string name(Kind k);

// sets the style; builds the font atlas when the kind or scale changed (returns true:
// the renderer must upload the font texture again).  font_dir: shared/fonts.
bool apply(Kind k, int scale, const std::string& font_dir);
float px(float v);   // v x scale

// ---------------------------------------------------------------- widgets
bool Button(const char* label, ImVec2 size = ImVec2(0, 0), bool is_default = false, bool enabled = true);
bool Checkbox(const char* label, bool* v, bool enabled = true);
bool Radio(const char* label, bool active, bool enabled = true);
void BeginGroupBox(const char* label, float width = 0.0f);
void EndGroupBox();
// a round lamp, on = colour, off = dark
void Lamp(const char* label, bool on, ImU32 on_col, bool known = true);
void Bevel(ImDrawList* dl, ImVec2 a, ImVec2 b, bool sunken, int width = 1);
// 32 x 32 (x scale) program-group icon drawn from primitives; returns clicked (double click opens)
enum class Icon { Tx, Rx, Pll, Cdr, Console, Capture, Log, Functions, Procedure, Cable, Dashboard, Results, Board };
bool IconButton(const char* label, Icon icon, bool* double_clicked = nullptr);
void DrawIcon(ImDrawList* dl, ImVec2 at, Icon icon, float size);

// list items and menus: 3.11 draws the highlighted item white on navy (ImGui would keep
// the text black); the modern skin calls ImGui directly
bool Selectable(const char* label, bool selected = false, ImGuiSelectableFlags flags = 0, ImVec2 size = ImVec2(0, 0));
bool MenuItem(const char* label, const char* shortcut = nullptr, bool selected = false, bool enabled = true);
bool MenuItem(const char* label, const char* shortcut, bool* p_selected, bool enabled = true);
bool BeginMenu(const char* label, bool enabled = true);
void EndMenu();

// ---------------------------------------------------------------- MDI windows
struct MdiState {
    bool maximized = false;
    bool minimized = false;
    bool place = false;      // move / resize once (Window menu: cascade, tile)
    ImVec2 place_pos{0, 0}, place_size{0, 0};   // place_pos relative to the workspace
    bool focus = false;      // bring to the front once
};
// a child window of the main window with the skin's chrome: system box (closes on a
// double click), centred title, minimise / maximise boxes.  `workspace` is the client
// area of the main window (between menu bar and status bar).
bool MdiBegin(const char* title, bool* open, MdiState& st, ImVec2 default_pos, ImVec2 default_size,
              ImRect workspace, ImGuiWindowFlags flags = 0);
void MdiEnd();

// modal dialog with an icon (i / ! / ?)
enum class DlgIcon { None, Info, Warn, Question };
bool BeginDialog(const char* title, bool* open = nullptr, DlgIcon icon = DlgIcon::None);
void EndDialog();

}  // namespace afeui::skin
