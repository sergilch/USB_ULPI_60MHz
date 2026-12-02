// skin.cpp - see skin.hpp
#include "skin/skin.hpp"

#include <algorithm>
#include <cmath>
#include <vector>

#include "afe/lang.hpp"
#include "app/actionlog.hpp"
#include "imgui_internal.h"
#include "misc/freetype/imgui_freetype.h"

namespace afeui::skin {

namespace {

Kind g_kind = Kind::Win311;
int g_scale = 0;   // 0: not applied yet
Fonts g_fonts;
std::string g_font_dir;
Kind g_font_kind = Kind::Modern;
int g_font_scale = 0;
const ImFontAtlas* g_font_atlas = nullptr;
std::string g_font_dir_built;   // the atlas the fonts belong to (a new context: rebuild)

constexpr ImU32 rgb(unsigned r, unsigned g, unsigned b) { return IM_COL32(r, g, b, 255); }

const Palette P311 = {
    rgb(192, 192, 192),  // face
    rgb(255, 255, 255),  // light
    rgb(128, 128, 128),  // shadow
    rgb(0, 0, 0),        // dark
    rgb(255, 255, 255),  // window
    rgb(0, 0, 0),        // text
    rgb(128, 128, 128),  // text_disabled
    rgb(0, 0, 128),      // title_active
    rgb(255, 255, 255),  // title_active_text
    rgb(255, 255, 255),  // title_inactive
    rgb(0, 0, 0),        // title_inactive_text
    rgb(255, 255, 255),  // workspace (application workspace)
    rgb(0, 0, 128),      // highlight
    rgb(255, 255, 255),  // highlight_text
    rgb(0, 0, 0),        // frame
    rgb(0, 128, 0),      // ok
    rgb(128, 128, 0),    // warn
    rgb(255, 0, 0),      // bad
};

const Palette PMOD = {
    rgb(225, 228, 232), rgb(255, 255, 255), rgb(160, 166, 175), rgb(90, 96, 105), rgb(248, 249, 251),
    rgb(28, 32, 38),    rgb(140, 146, 155), rgb(44, 100, 190), rgb(255, 255, 255), rgb(222, 226, 232),
    rgb(70, 76, 85),    rgb(205, 212, 222), rgb(44, 100, 190), rgb(255, 255, 255), rgb(170, 176, 186),
    rgb(30, 150, 70),   rgb(200, 140, 0),   rgb(210, 50, 50),
};

ImVec4 c4(ImU32 c) { return ImGui::ColorConvertU32ToFloat4(c); }

bool is311() { return g_kind == Kind::Win311; }

// glyphs: Latin-1, Latin Extended-A, Greek, Cyrillic, punctuation, arrows, maths, box drawing
const ImWchar RANGES[] = {0x0020, 0x017F, 0x0370, 0x03FF, 0x0400, 0x052F, 0x2010, 0x205E, 0x2070, 0x209F,
                          0x20AC, 0x20AC, 0x2100, 0x215F, 0x2190, 0x21FF, 0x2200, 0x22FF, 0x2300, 0x23FF,
                          0x2500, 0x25FF, 0};

void build_fonts() {
    ImGuiIO& io = ImGui::GetIO();
    io.Fonts->Clear();
    float s = static_cast<float>(g_scale);
    ImFontConfig cfg;
    cfg.OversampleH = cfg.OversampleV = 1;
    cfg.PixelSnapH = true;
    if (is311()) {
        cfg.FontBuilderFlags = ImGuiFreeTypeBuilderFlags_Monochrome | ImGuiFreeTypeBuilderFlags_MonoHinting;
        cfg.GlyphExtraAdvanceX = s;   // a pixel between glyphs, as the bitmap System font had
    }
    else cfg.FontBuilderFlags = ImGuiFreeTypeBuilderFlags_LightHinting;
    auto add = [&](const char* file, float size) {
        std::string path = g_font_dir + "/" + file;
        ImFont* f = io.Fonts->AddFontFromFileTTF(path.c_str(), size, &cfg, RANGES);
        if (!f) f = io.Fonts->AddFontDefault();
        return f;
    };
    if (is311()) {
        g_fonts.bold = add("NotoSans-Bold.ttf", 13.0f * s);
        g_fonts.ui = g_fonts.bold;   // the 3.11 System font is bold everywhere
        g_fonts.mono = add("NotoSansMono-Regular.ttf", 13.0f * s);
    } else {
        g_fonts.ui = add("NotoSans-Regular.ttf", 15.0f * s);
        g_fonts.bold = add("NotoSans-Bold.ttf", 15.0f * s);
        g_fonts.mono = add("NotoSansMono-Regular.ttf", 14.0f * s);
    }
    io.FontDefault = g_fonts.ui;
    io.Fonts->Build();
    g_font_kind = g_kind;
    g_font_scale = g_scale;
    g_font_atlas = io.Fonts;
    g_font_dir_built = g_font_dir;
}

void style_311(ImGuiStyle& st) {
    st = ImGuiStyle();
    const Palette& p = P311;
    st.WindowRounding = st.ChildRounding = st.FrameRounding = st.PopupRounding = st.ScrollbarRounding =
        st.GrabRounding = st.TabRounding = 0.0f;
    st.WindowBorderSize = 1.0f;
    st.ChildBorderSize = 1.0f;
    st.PopupBorderSize = 1.0f;
    st.FrameBorderSize = 1.0f;
    st.WindowPadding = ImVec2(6, 6);
    st.FramePadding = ImVec2(4, 2);
    st.ItemSpacing = ImVec2(6, 4);
    st.ItemInnerSpacing = ImVec2(4, 4);
    st.IndentSpacing = 16;
    st.ScrollbarSize = 17;
    st.GrabMinSize = 17;
    st.WindowTitleAlign = ImVec2(0.5f, 0.5f);
    st.WindowMinSize = ImVec2(120, 60);
    st.AntiAliasedLines = st.AntiAliasedFill = st.AntiAliasedLinesUseTex = false;
    st.SeparatorTextBorderSize = 1.0f;
    ImVec4* c = st.Colors;
    for (int i = 0; i < ImGuiCol_COUNT; ++i) c[i] = c4(p.face);
    c[ImGuiCol_Text] = c4(p.text);
    c[ImGuiCol_TextDisabled] = c4(p.text_disabled);
    c[ImGuiCol_WindowBg] = c[ImGuiCol_ChildBg] = c[ImGuiCol_PopupBg] = c4(p.window);
    c[ImGuiCol_Border] = c4(p.frame);
    c[ImGuiCol_BorderShadow] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_FrameBg] = c[ImGuiCol_FrameBgHovered] = c[ImGuiCol_FrameBgActive] = c4(p.window);
    c[ImGuiCol_TitleBg] = c[ImGuiCol_TitleBgCollapsed] = c4(p.title_inactive);
    c[ImGuiCol_TitleBgActive] = c4(p.title_active);
    c[ImGuiCol_MenuBarBg] = c4(p.window);
    c[ImGuiCol_ScrollbarBg] = c4(rgb(224, 224, 224));
    c[ImGuiCol_ScrollbarGrab] = c[ImGuiCol_ScrollbarGrabHovered] = c[ImGuiCol_ScrollbarGrabActive] = c4(p.face);
    c[ImGuiCol_CheckMark] = c4(p.text);
    c[ImGuiCol_SliderGrab] = c[ImGuiCol_SliderGrabActive] = c4(p.face);
    c[ImGuiCol_Button] = c[ImGuiCol_ButtonHovered] = c4(p.face);
    c[ImGuiCol_ButtonActive] = c4(p.shadow);
    c[ImGuiCol_Header] = c[ImGuiCol_HeaderHovered] = c[ImGuiCol_HeaderActive] = c4(p.highlight);
    c[ImGuiCol_Separator] = c[ImGuiCol_SeparatorHovered] = c[ImGuiCol_SeparatorActive] = c4(p.shadow);
    c[ImGuiCol_ResizeGrip] = c[ImGuiCol_ResizeGripHovered] = c[ImGuiCol_ResizeGripActive] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_Tab] = c[ImGuiCol_TabHovered] = c4(p.face);
    c[ImGuiCol_TabSelected] = c4(p.window);
    c[ImGuiCol_TabSelectedOverline] = c4(p.frame);
    c[ImGuiCol_TabDimmed] = c[ImGuiCol_TabDimmedSelected] = c4(p.face);
    c[ImGuiCol_TableHeaderBg] = c4(p.face);
    c[ImGuiCol_TableBorderStrong] = c[ImGuiCol_TableBorderLight] = c4(p.shadow);
    c[ImGuiCol_TableRowBg] = c4(p.window);
    c[ImGuiCol_TableRowBgAlt] = c4(rgb(240, 240, 240));
    c[ImGuiCol_TextSelectedBg] = c4(p.highlight);
    c[ImGuiCol_PlotLines] = c[ImGuiCol_PlotHistogram] = c4(p.title_active);
    c[ImGuiCol_PlotLinesHovered] = c[ImGuiCol_PlotHistogramHovered] = c4(p.accent_bad);
    c[ImGuiCol_DragDropTarget] = c4(p.highlight);
    c[ImGuiCol_NavCursor] = c4(p.frame);
    c[ImGuiCol_ModalWindowDimBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_NavWindowingDimBg] = ImVec4(0, 0, 0, 0);
}

void style_modern(ImGuiStyle& st) {
    st = ImGuiStyle();
    ImGui::StyleColorsLight(&st);
    const Palette& p = PMOD;
    st.WindowRounding = 6;
    st.ChildRounding = 4;
    st.FrameRounding = 4;
    st.PopupRounding = 4;
    st.ScrollbarRounding = 6;
    st.GrabRounding = 4;
    st.TabRounding = 4;
    st.WindowBorderSize = 1;
    st.FrameBorderSize = 1;
    st.WindowPadding = ImVec2(8, 8);
    st.FramePadding = ImVec2(6, 3);
    st.ItemSpacing = ImVec2(8, 5);
    st.ScrollbarSize = 12;
    st.WindowTitleAlign = ImVec2(0.5f, 0.5f);
    st.WindowMinSize = ImVec2(120, 60);
    ImVec4* c = st.Colors;
    c[ImGuiCol_Text] = c4(p.text);
    c[ImGuiCol_TextDisabled] = c4(p.text_disabled);
    c[ImGuiCol_WindowBg] = c[ImGuiCol_PopupBg] = c4(p.window);
    c[ImGuiCol_ChildBg] = c4(p.window);
    c[ImGuiCol_Border] = c4(p.frame);
    c[ImGuiCol_FrameBg] = c4(rgb(255, 255, 255));
    c[ImGuiCol_FrameBgHovered] = c4(rgb(240, 245, 252));
    c[ImGuiCol_FrameBgActive] = c4(rgb(228, 238, 250));
    c[ImGuiCol_MenuBarBg] = c4(rgb(238, 240, 243));
    c[ImGuiCol_Button] = c4(rgb(232, 235, 240));
    c[ImGuiCol_ButtonHovered] = c4(rgb(214, 226, 245));
    c[ImGuiCol_ButtonActive] = c4(rgb(186, 208, 240));
    c[ImGuiCol_Header] = c4(rgb(208, 224, 248));
    c[ImGuiCol_HeaderHovered] = c4(rgb(220, 232, 250));
    c[ImGuiCol_HeaderActive] = c4(rgb(190, 212, 245));
    c[ImGuiCol_CheckMark] = c4(p.highlight);
    c[ImGuiCol_SliderGrab] = c[ImGuiCol_SliderGrabActive] = c4(p.highlight);
    c[ImGuiCol_TitleBgActive] = c4(p.title_active);
    c[ImGuiCol_TitleBg] = c4(p.title_inactive);
    c[ImGuiCol_ModalWindowDimBg] = ImVec4(0.1f, 0.12f, 0.15f, 0.25f);
}

// --------------------------------------------------------------- group boxes
struct Group {
    ImVec2 start;
    std::string label;
    float width;
};
std::vector<Group> g_groups;

// --------------------------------------------------------------- MDI
struct MdiFrame {
    ImGuiWindow* outer;
    MdiState* st;
    const char* title;
    bool* open;
};
std::vector<MdiFrame> g_mdi;
int g_icon_slot = 0;
int g_icon_frame = -1;

}  // namespace

Kind kind() { return g_kind; }
int scale() { return g_scale; }
const Palette& pal() { return is311() ? P311 : PMOD; }
const Fonts& fonts() { return g_fonts; }
std::string name(Kind k) { return k == Kind::Win311 ? "Windows 3.11" : "modern"; }
float px(float v) { return v * static_cast<float>(g_scale ? g_scale : 1); }

bool apply(Kind k, int sc, const std::string& font_dir) {
    sc = std::clamp(sc, 1, 4);
    g_kind = k;
    g_scale = sc;
    g_font_dir = font_dir;
    ImGuiStyle& st = ImGui::GetStyle();
    if (k == Kind::Win311) style_311(st);
    else style_modern(st);
    st.ScaleAllSizes(static_cast<float>(sc));
    if (k == Kind::Win311) {   // whole pixels after scaling
        st.AntiAliasedLines = st.AntiAliasedFill = st.AntiAliasedLinesUseTex = false;
        st.WindowBorderSize = st.FrameBorderSize = st.PopupBorderSize = st.ChildBorderSize = static_cast<float>(sc);
    }
    // a new context may get its atlas at the old address: check that the font is in it
    const ImFontAtlas* atlas = ImGui::GetIO().Fonts;
    bool ours = g_fonts.ui && atlas == g_font_atlas &&
                std::find(atlas->Fonts.begin(), atlas->Fonts.end(), g_fonts.ui) != atlas->Fonts.end();
    bool rebuild = g_font_kind != k || g_font_scale != sc || !ours || g_font_dir_built != font_dir;
    if (rebuild) build_fonts();
    return rebuild;
}

// ====================================================================== drawing helpers
void Bevel(ImDrawList* dl, ImVec2 a, ImVec2 b, bool sunken, int width) {
    const Palette& p = pal();
    float s = px(1);
    for (int i = 0; i < width; ++i) {
        float o = static_cast<float>(i) * s;
        ImU32 tl = sunken ? p.shadow : p.light, br = sunken ? p.light : p.shadow;
        dl->AddRectFilled(ImVec2(a.x + o, a.y + o), ImVec2(b.x - o, a.y + o + s), tl);
        dl->AddRectFilled(ImVec2(a.x + o, a.y + o), ImVec2(a.x + o + s, b.y - o), tl);
        dl->AddRectFilled(ImVec2(a.x + o, b.y - o - s), ImVec2(b.x - o, b.y - o), br);
        dl->AddRectFilled(ImVec2(b.x - o - s, a.y + o), ImVec2(b.x - o, b.y - o), br);
    }
}

static void Rect1(ImDrawList* dl, ImVec2 a, ImVec2 b, ImU32 col) {   // a 1-unit frame inside a..b
    float s = px(1);
    dl->AddRectFilled(a, ImVec2(b.x, a.y + s), col);
    dl->AddRectFilled(ImVec2(a.x, b.y - s), b, col);
    dl->AddRectFilled(a, ImVec2(a.x + s, b.y), col);
    dl->AddRectFilled(ImVec2(b.x - s, a.y), b, col);
}

static void Triangle(ImDrawList* dl, ImVec2 c, float half, bool up, ImU32 col) {
    // pixel staircase so it stays crisp without anti-aliasing
    float s = px(1);
    int rows = static_cast<int>(half / s);
    for (int r = 0; r < rows; ++r) {
        float w = static_cast<float>(rows - r) * s;
        float y = up ? c.y + static_cast<float>(rows / 2 - r) * s : c.y + static_cast<float>(r - rows / 2) * s;
        dl->AddRectFilled(ImVec2(c.x - w + s, y), ImVec2(c.x + w, y + s), col);
    }
}

// ====================================================================== widgets
static bool button_impl(const char* label, ImVec2 size, bool is_default, bool enabled) {
    if (!is311()) {
        if (!enabled) ImGui::BeginDisabled();
        bool r = ImGui::Button(label, size);
        if (!enabled) ImGui::EndDisabled();
        return r;
    }
    ImGuiWindow* w = ImGui::GetCurrentWindow();
    if (w->SkipItems) return false;
    const ImGuiStyle& st = ImGui::GetStyle();
    ImGuiID id = w->GetID(label);
    ImVec2 ts = ImGui::CalcTextSize(label, nullptr, true);
    float s = px(1);
    ImVec2 sz = ImGui::CalcItemSize(size, std::max(ts.x + st.FramePadding.x * 2 + 8 * s, 56 * s),
                                    ts.y + st.FramePadding.y * 2 + 4 * s);
    ImVec2 pos = w->DC.CursorPos;
    ImRect bb(pos, ImVec2(pos.x + sz.x, pos.y + sz.y));
    ImGui::ItemSize(sz, st.FramePadding.y);
    if (!ImGui::ItemAdd(bb, id)) return false;
    bool hovered = false, held = false;
    bool pressed = enabled ? ImGui::ButtonBehavior(bb, id, &hovered, &held) : false;
    const Palette& p = pal();
    ImDrawList* dl = w->DrawList;
    ImVec2 a = bb.Min, b = bb.Max;
    // black outline with the corners left out (3.11 button), heavy for the default button
    dl->AddRectFilled(ImVec2(a.x + s, a.y), ImVec2(b.x - s, b.y), p.dark);
    dl->AddRectFilled(ImVec2(a.x, a.y + s), ImVec2(b.x, b.y - s), p.dark);
    float o = is_default ? 2 * s : s;
    ImVec2 ia(a.x + o, a.y + o), ib(b.x - o, b.y - o);
    dl->AddRectFilled(ia, ib, p.face);
    bool down = held && hovered;
    if (down) {
        dl->AddRectFilled(ia, ImVec2(ib.x, ia.y + s), p.shadow);
        dl->AddRectFilled(ia, ImVec2(ia.x + s, ib.y), p.shadow);
    } else {
        Bevel(dl, ia, ib, false, 2);
    }
    ImVec2 tp(std::floor((a.x + b.x - ts.x) * 0.5f) + (down ? s : 0), std::floor((a.y + b.y - ts.y) * 0.5f) + (down ? s : 0));
    if (enabled) {
        ImGui::RenderText(tp, label);
    } else {
        ImGui::PushStyleColor(ImGuiCol_Text, p.light);
        ImGui::RenderText(ImVec2(tp.x + s, tp.y + s), label);
        ImGui::PopStyleColor();
        ImGui::PushStyleColor(ImGuiCol_Text, p.shadow);
        ImGui::RenderText(tp, label);
        ImGui::PopStyleColor();
    }
    if (ImGui::IsItemFocused() && g_kind == Kind::Win311 && ImGui::GetIO().NavVisible) {
        // dotted focus rectangle around the label
        for (float x = tp.x - 2 * s; x < tp.x + ts.x + 2 * s; x += 2 * s) {
            dl->AddRectFilled(ImVec2(x, tp.y - s), ImVec2(x + s, tp.y), p.dark);
            dl->AddRectFilled(ImVec2(x, tp.y + ts.y), ImVec2(x + s, tp.y + ts.y + s), p.dark);
        }
    }
    return pressed;
}

static bool checkbox_impl(const char* label, bool* v, bool enabled) {
    if (!is311()) {
        if (!enabled) ImGui::BeginDisabled();
        bool r = ImGui::Checkbox(label, v);
        if (!enabled) ImGui::EndDisabled();
        return r;
    }
    ImGuiWindow* w = ImGui::GetCurrentWindow();
    if (w->SkipItems) return false;
    const ImGuiStyle& st = ImGui::GetStyle();
    ImGuiID id = w->GetID(label);
    ImVec2 ts = ImGui::CalcTextSize(label, nullptr, true);
    float s = px(1), box = 13 * s;
    float h = std::max(box, ts.y);
    ImVec2 pos = w->DC.CursorPos;
    ImRect bb(pos, ImVec2(pos.x + box + (ts.x > 0 ? st.ItemInnerSpacing.x + ts.x : 0), pos.y + h));
    ImGui::ItemSize(bb, 0);
    if (!ImGui::ItemAdd(bb, id)) return false;
    bool hovered = false, held = false;
    bool pressed = enabled && ImGui::ButtonBehavior(bb, id, &hovered, &held);
    if (pressed) {
        *v = !*v;
        ImGui::MarkItemEdited(id);
    }
    const Palette& p = pal();
    ImDrawList* dl = w->DrawList;
    float by = std::floor(pos.y + (h - box) * 0.5f);
    ImVec2 a(pos.x, by), b(pos.x + box, by + box);
    dl->AddRectFilled(a, b, held && hovered ? p.face : p.window);
    Rect1(dl, a, b, enabled ? p.dark : p.shadow);
    if (*v) {   // the cross
        int n = static_cast<int>(box / s) - 4;
        for (int i = 0; i < n; ++i) {
            float x0 = a.x + 2 * s + static_cast<float>(i) * s, y0 = a.y + 2 * s + static_cast<float>(i) * s;
            float y1 = b.y - 3 * s - static_cast<float>(i) * s;
            dl->AddRectFilled(ImVec2(x0, y0), ImVec2(x0 + s, y0 + s), enabled ? p.dark : p.shadow);
            dl->AddRectFilled(ImVec2(x0, y1), ImVec2(x0 + s, y1 + s), enabled ? p.dark : p.shadow);
        }
    }
    if (ts.x > 0) {
        if (!enabled) ImGui::PushStyleColor(ImGuiCol_Text, p.text_disabled);
        ImGui::RenderText(ImVec2(b.x + st.ItemInnerSpacing.x, std::floor(pos.y + (h - ts.y) * 0.5f)), label);
        if (!enabled) ImGui::PopStyleColor();
    }
    return pressed;
}

static bool radio_impl(const char* label, bool active, bool enabled) {
    if (!is311()) {
        if (!enabled) ImGui::BeginDisabled();
        bool r = ImGui::RadioButton(label, active);
        if (!enabled) ImGui::EndDisabled();
        return r;
    }
    ImGuiWindow* w = ImGui::GetCurrentWindow();
    if (w->SkipItems) return false;
    const ImGuiStyle& st = ImGui::GetStyle();
    ImGuiID id = w->GetID(label);
    ImVec2 ts = ImGui::CalcTextSize(label, nullptr, true);
    float s = px(1), box = 12 * s;
    float h = std::max(box, ts.y);
    ImVec2 pos = w->DC.CursorPos;
    ImRect bb(pos, ImVec2(pos.x + box + (ts.x > 0 ? st.ItemInnerSpacing.x + ts.x : 0), pos.y + h));
    ImGui::ItemSize(bb, 0);
    if (!ImGui::ItemAdd(bb, id)) return false;
    bool hovered = false, held = false;
    bool pressed = enabled && ImGui::ButtonBehavior(bb, id, &hovered, &held);
    if (pressed) ImGui::MarkItemEdited(id);
    const Palette& p = pal();
    ImDrawList* dl = w->DrawList;
    float by = std::floor(pos.y + (h - box) * 0.5f);
    // pixel circle: rows of a 12 x 12 disc
    static const int R[12][2] = {{4, 8}, {2, 10}, {1, 11}, {1, 11}, {0, 12}, {0, 12},
                                 {0, 12}, {0, 12}, {1, 11}, {1, 11}, {2, 10}, {4, 8}};
    for (int r = 0; r < 12; ++r) {
        float y = by + static_cast<float>(r) * s;
        dl->AddRectFilled(ImVec2(pos.x + static_cast<float>(R[r][0]) * s, y), ImVec2(pos.x + static_cast<float>(R[r][1]) * s, y + s),
                          enabled ? p.dark : p.shadow);
        if (r > 0 && r < 11) {
            int l = R[r][0] + 1, rr = R[r][1] - 1;
            if (r == 1 || r == 10) { l = R[r][0] + 2; rr = R[r][1] - 2; }
            dl->AddRectFilled(ImVec2(pos.x + static_cast<float>(l) * s, y), ImVec2(pos.x + static_cast<float>(rr) * s, y + s),
                              held && hovered ? p.face : p.window);
        }
    }
    if (active)
        for (int r = 4; r < 8; ++r) {
            int l = r == 4 || r == 7 ? 5 : 4, rr = r == 4 || r == 7 ? 7 : 8;
            float y = by + static_cast<float>(r) * s;
            dl->AddRectFilled(ImVec2(pos.x + static_cast<float>(l) * s, y), ImVec2(pos.x + static_cast<float>(rr) * s, y + s),
                              enabled ? p.dark : p.shadow);
        }
    if (ts.x > 0) {
        if (!enabled) ImGui::PushStyleColor(ImGuiCol_Text, p.text_disabled);
        ImGui::RenderText(ImVec2(pos.x + box + st.ItemInnerSpacing.x, std::floor(pos.y + (h - ts.y) * 0.5f)), label);
        if (!enabled) ImGui::PopStyleColor();
    }
    return pressed;
}

void BeginGroupBox(const char* label, float width) {
    ImVec2 start = ImGui::GetCursorScreenPos();
    g_groups.push_back({start, label, width});
    float lh = ImGui::GetTextLineHeight();
    ImGui::Dummy(ImVec2(width > 0 ? width : 0, std::floor(lh * 0.5f) + px(4)));
    ImGui::Indent(px(8));
    ImGui::BeginGroup();
}

void EndGroupBox() {
    ImGui::EndGroup();
    ImGui::Unindent(px(8));
    Group g = g_groups.back();
    g_groups.pop_back();
    ImVec2 mx = ImGui::GetItemRectMax();
    float right = std::max(mx.x + px(8), g.width > 0 ? g.start.x + g.width : 0.0f);
    ImGui::Dummy(ImVec2(0, px(2)));
    float bottom = ImGui::GetCursorScreenPos().y;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const Palette& p = pal();
    float lh = ImGui::GetTextLineHeight();
    float top = g.start.y + std::floor(lh * 0.5f);
    ImVec2 a(g.start.x, top), b(right, bottom);
    if (is311()) {
        Rect1(dl, a, b, p.shadow);
        Rect1(dl, ImVec2(a.x + px(1), a.y + px(1)), ImVec2(b.x + px(1), b.y + px(1)), p.light);
        Rect1(dl, a, b, p.shadow);
    } else {
        dl->AddRect(a, b, p.frame, 4.0f);
    }
    ImVec2 ts = ImGui::CalcTextSize(g.label.c_str());
    ImVec2 tp(a.x + px(8), g.start.y);
    ImU32 bg = ImGui::GetColorU32(ImGuiCol_WindowBg);
    if (ImGui::GetCurrentWindow()->Flags & ImGuiWindowFlags_ChildWindow) bg = ImGui::GetColorU32(ImGuiCol_ChildBg);
    dl->AddRectFilled(ImVec2(tp.x - px(2), tp.y), ImVec2(tp.x + ts.x + px(2), tp.y + ts.y), bg);
    dl->AddText(tp, p.text, g.label.c_str());
    ImGui::SetCursorScreenPos(ImVec2(g.start.x, bottom + px(2)));
    ImGui::Dummy(ImVec2(right - g.start.x, 0));
}

void Lamp(const char* label, bool on, ImU32 on_col, bool known) {
    const Palette& p = pal();
    float d = std::floor(ImGui::GetTextLineHeight() * 0.8f);
    ImVec2 pos = ImGui::GetCursorScreenPos();
    float y = pos.y + std::floor((ImGui::GetTextLineHeight() - d) * 0.5f);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImU32 col = !known ? p.face : on ? on_col : p.shadow;
    if (is311()) {
        dl->AddRectFilled(ImVec2(pos.x, y), ImVec2(pos.x + d, y + d), col);
        Rect1(dl, ImVec2(pos.x, y), ImVec2(pos.x + d, y + d), p.dark);
    } else {
        dl->AddCircleFilled(ImVec2(pos.x + d * 0.5f, y + d * 0.5f), d * 0.5f, col);
    }
    ImGui::Dummy(ImVec2(d, ImGui::GetTextLineHeight()));
    if (label && *label) {
        ImGui::SameLine(0, px(4));
        ImGui::TextUnformatted(label);
    }
}

// ====================================================================== lists, menus
static bool predict_hover(ImVec2 a, ImVec2 b) {
    return ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) && ImGui::IsMouseHoveringRect(a, b);
}

static bool selectable_impl(const char* label, bool selected, ImGuiSelectableFlags flags, ImVec2 size) {
    if (!is311()) return ImGui::Selectable(label, selected, flags, size);
    ImVec2 p = ImGui::GetCursorScreenPos();
    float w = size.x > 0 ? size.x : ImGui::GetContentRegionAvail().x;
    float h = size.y > 0 ? size.y : ImGui::GetTextLineHeight();
    bool hot = selected || predict_hover(p, ImVec2(p.x + w, p.y + h));
    if (hot) ImGui::PushStyleColor(ImGuiCol_Text, pal().highlight_text);
    bool r = ImGui::Selectable(label, selected, flags, size);
    if (hot) ImGui::PopStyleColor();
    return r;
}

static bool menu_item_impl(const char* label, const char* shortcut, bool selected, bool enabled) {
    if (!is311()) return ImGui::MenuItem(label, shortcut, selected, enabled);
    ImVec2 p = ImGui::GetCursorScreenPos();
    bool hot = enabled && predict_hover(p, ImVec2(p.x + ImGui::GetContentRegionAvail().x, p.y + ImGui::GetTextLineHeight()));
    if (hot) {
        ImGui::PushStyleColor(ImGuiCol_Text, pal().highlight_text);
        ImGui::PushStyleColor(ImGuiCol_TextDisabled, pal().highlight_text);
    }
    bool r = ImGui::MenuItem(label, shortcut, selected, enabled);
    if (hot) ImGui::PopStyleColor(2);
    return r;
}

static bool menu_item_impl(const char* label, const char* shortcut, bool* p_selected, bool enabled) {
    if (MenuItem(label, shortcut, p_selected ? *p_selected : false, enabled)) {
        if (p_selected) *p_selected = !*p_selected;
        return true;
    }
    return false;
}

static std::vector<bool> g_menu_push;

bool BeginMenu(const char* label, bool enabled) {
    if (!is311()) return ImGui::BeginMenu(label, enabled);
    ImGuiWindow* w = ImGui::GetCurrentWindow();
    bool open = ImGui::IsPopupOpen(w->GetID(label), ImGuiPopupFlags_None);
    ImVec2 p = ImGui::GetCursorScreenPos();
    bool bar = w->DC.LayoutType == ImGuiLayoutType_Horizontal;
    float sp = ImGui::GetStyle().ItemSpacing.x;
    ImVec2 a = bar ? ImVec2(p.x - sp * 0.5f, p.y) : p;
    ImVec2 b = bar ? ImVec2(p.x + ImGui::CalcTextSize(label, nullptr, true).x + sp * 0.5f, p.y + ImGui::GetTextLineHeight())
                   : ImVec2(p.x + ImGui::GetContentRegionAvail().x, p.y + ImGui::GetTextLineHeight());
    bool hot = enabled && (open || predict_hover(a, b));
    if (hot) ImGui::PushStyleColor(ImGuiCol_Text, pal().highlight_text);
    bool r = ImGui::BeginMenu(label, enabled);
    if (hot) {
        ImGui::PopStyleColor();
        // the menu window began with the pushed colour counted: keep the stack depth, black text
        if (r) ImGui::PushStyleColor(ImGuiCol_Text, pal().text);
    }
    if (r) g_menu_push.push_back(hot);
    return r;
}

void EndMenu() {
    if (!g_menu_push.empty()) {
        if (g_menu_push.back()) ImGui::PopStyleColor();
        g_menu_push.pop_back();
    }
    ImGui::EndMenu();
}

// ====================================================================== icons
void DrawIcon(ImDrawList* dl, ImVec2 at, Icon icon, float size) {
    const float u = size / 16.0f;   // one "pixel" of the 16 x 16 grid (2 x 2 screen pixels at 32 px)
    auto R = [&](float x0, float y0, float x1, float y1, ImU32 c) {
        dl->AddRectFilled(ImVec2(at.x + x0 * u, at.y + y0 * u), ImVec2(at.x + x1 * u, at.y + y1 * u), c);
    };
    const ImU32 K = rgb(0, 0, 0), W = rgb(255, 255, 255), G = rgb(192, 192, 192), D = rgb(128, 128, 128),
                N = rgb(0, 0, 128), B = rgb(0, 0, 255), Rr = rgb(255, 0, 0), Gr = rgb(0, 128, 0), Lg = rgb(0, 255, 0),
                Y = rgb(255, 255, 0), C = rgb(0, 128, 128), Cy = rgb(0, 255, 255), Mg = rgb(128, 0, 128);
    auto chip = [&](float x, float y) {   // 8 x 8 chip with pins
        for (int i = 0; i < 3; ++i) {
            float px_ = x + 1.5f + static_cast<float>(i) * 2;
            R(px_, y - 1, px_ + 1, y, D);
            R(px_, y + 8, px_ + 1, y + 9, D);
        }
        R(x, y, x + 8, y + 8, K);
        R(x + 1, y + 1, x + 7, y + 7, rgb(64, 64, 64));
        R(x + 1, y + 1, x + 2, y + 2, W);
    };
    switch (icon) {
    case Icon::Tx:
        chip(1, 4);
        R(9, 7, 13, 9, Rr);
        R(12, 5, 13, 11, Rr);
        R(13, 6, 14, 10, Rr);
        R(14, 7, 15, 9, Rr);
        break;
    case Icon::Rx:
        chip(7, 4);
        R(1, 7, 5, 9, Gr);
        R(4, 5, 5, 11, Gr);
        R(5, 6, 6, 10, Gr);
        R(6, 7, 7, 9, Gr);
        break;
    case Icon::Pll:
        R(1, 2, 15, 14, K);
        R(2, 3, 14, 13, N);
        for (int x = 0; x < 11; ++x) {
            float y = 8 - 3.0f * std::round(std::sin(static_cast<float>(x) * 0.785f) * 1.0f);
            R(3 + static_cast<float>(x), y, 4 + static_cast<float>(x), y + 1, Y);
        }
        break;
    case Icon::Cdr:
        R(1, 1, 9, 9, K);
        R(2, 2, 8, 8, W);
        R(4.5f, 3, 5.5f, 5.5f, K);
        R(4.5f, 4.5f, 7, 5.5f, K);
        R(1, 11, 3, 12, Gr);
        R(3, 11, 4, 15, Gr);
        R(4, 14, 7, 15, Gr);
        R(7, 11, 8, 15, Gr);
        R(8, 11, 11, 12, Gr);
        R(11, 11, 12, 15, Gr);
        R(12, 14, 15, 15, Gr);
        R(10, 3, 15, 4, Rr);
        R(10, 6, 15, 7, Rr);
        break;
    case Icon::Console:
        R(1, 2, 15, 14, D);
        R(2, 3, 14, 13, K);
        R(3, 5, 4, 6, Lg);
        R(4, 6, 5, 7, Lg);
        R(3, 7, 4, 8, Lg);
        R(6, 10, 9, 11, Lg);
        R(1, 1, 15, 2, N);
        break;
    case Icon::Capture:
        R(0, 2, 16, 14, G);
        R(1, 3, 12, 13, K);
        R(13, 4, 15, 6, D);
        R(13, 8, 15, 10, D);
        R(2, 9, 4, 10, Cy);
        R(4, 5, 5, 10, Cy);
        R(5, 5, 7, 6, Cy);
        R(7, 5, 8, 10, Cy);
        R(8, 9, 11, 10, Cy);
        break;
    case Icon::Log:
        R(3, 1, 13, 15, K);
        R(4, 2, 12, 14, W);
        for (int i = 0; i < 5; ++i) R(5, 4 + static_cast<float>(i) * 2, 11 - static_cast<float>(i % 2) * 2, 5 + static_cast<float>(i) * 2, D);
        break;
    case Icon::Functions:
        R(1, 1, 15, 15, W);
        R(2, 2, 3, 14, K);
        R(2, 13, 14, 14, K);
        for (int x = 0; x < 10; ++x) {
            float y = 12 - static_cast<float>(x) * static_cast<float>(x) / 9.0f;
            R(4 + static_cast<float>(x), y, 5 + static_cast<float>(x), y + 1, Rr);
        }
        break;
    case Icon::Procedure:
        R(2, 2, 14, 15, D);
        R(3, 3, 13, 14, W);
        R(6, 1, 10, 3, K);
        for (int i = 0; i < 3; ++i) {
            float y = 5 + static_cast<float>(i) * 3;
            R(4, y + 1, 5, y + 2, Gr);
            R(5, y + 2, 6, y + 3, Gr);
            R(6, y, 7, y + 2, Gr);
            R(8, y + 1, 12, y + 2, D);
        }
        break;
    case Icon::Cable:
        R(0, 3, 5, 9, C);
        R(11, 7, 16, 13, C);
        R(5, 5, 8, 6, K);
        R(7, 5, 8, 10, K);
        R(8, 9, 11, 10, K);
        break;
    case Icon::Dashboard:
        R(0, 4, 16, 12, G);
        R(1, 5, 15, 11, D);
        R(2, 7, 4, 9, Lg);
        R(5, 7, 7, 9, Y);
        R(8, 7, 10, 9, Rr);
        R(11, 7, 13, 9, Lg);
        break;
    case Icon::Results:
        R(1, 4, 15, 14, rgb(128, 128, 0));
        R(1, 3, 7, 4, rgb(128, 128, 0));
        R(2, 5, 14, 13, Y);
        break;
    case Icon::Board:
        R(1, 3, 15, 13, Gr);
        R(3, 5, 7, 9, K);
        R(9, 5, 13, 7, K);
        R(9, 9, 11, 11, Mg);
        R(2, 11, 14, 12, Y);
        (void)B;
        break;
    }
}

static bool icon_button_impl(const char* label, Icon icon, bool* double_clicked) {
    ImGuiWindow* w = ImGui::GetCurrentWindow();
    if (w->SkipItems) return false;
    ImGuiID id = w->GetID(label);
    float s = px(1), cell = 76 * s, isz = 32 * s;
    const char* end = ImGui::FindRenderedTextEnd(label);
    ImVec2 ts = ImGui::CalcTextSize(label, end, false, cell);
    ImVec2 pos = w->DC.CursorPos;
    ImRect bb(pos, ImVec2(pos.x + cell, pos.y + isz + 4 * s + ts.y + 2 * s));
    ImGui::ItemSize(bb, 0);
    if (!ImGui::ItemAdd(bb, id)) return false;
    bool hovered = false, held = false;
    bool pressed = ImGui::ButtonBehavior(bb, id, &hovered, &held, ImGuiButtonFlags_PressedOnClickRelease);
    if (double_clicked) *double_clicked = hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);
    ImDrawList* dl = w->DrawList;
    DrawIcon(dl, ImVec2(std::floor(pos.x + (cell - isz) * 0.5f), pos.y), icon, isz);
    const Palette& p = pal();
    bool sel = ImGui::IsItemFocused() || held;
    ImVec2 tp(std::floor(pos.x + (cell - ts.x) * 0.5f), pos.y + isz + 4 * s);
    if (sel) dl->AddRectFilled(ImVec2(tp.x - s, tp.y - s), ImVec2(tp.x + ts.x + s, tp.y + ts.y + s), p.highlight);
    ImGui::PushStyleColor(ImGuiCol_Text, sel ? p.highlight_text : p.text);
    ImGui::RenderTextWrapped(tp, label, end, cell);
    ImGui::PopStyleColor();
    return pressed;
}

// ====================================================================== MDI chrome
static float title_h() { return std::floor(ImGui::GetFontSize() + px(5)); }
static float frame_w() { return is311() ? px(4) : px(1); }

static bool BoxButton(ImGuiID id, ImRect r, int kind /*0 sys, 1 min, 2 max, 3 restore*/) {
    bool hovered = false, held = false;
    bool pressed = ImGui::ItemAdd(r, id) && ImGui::ButtonBehavior(r, id, &hovered, &held);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const Palette& p = pal();
    float s = px(1);
    if (is311()) {
        dl->AddRectFilled(r.Min, r.Max, p.face);
        if (kind == 0) {   // system box: the "spacebar"
            float y = std::floor((r.Min.y + r.Max.y) * 0.5f) - s;
            dl->AddRectFilled(ImVec2(r.Min.x + 3 * s, y), ImVec2(r.Max.x - 2 * s, y + 3 * s), p.dark);
            dl->AddRectFilled(ImVec2(r.Min.x + 4 * s, y + s), ImVec2(r.Max.x - 3 * s, y + 2 * s), p.light);
        } else {
            if (!(held && hovered)) Bevel(dl, r.Min, ImVec2(r.Max.x - s, r.Max.y - s), false, 1);
            ImVec2 c(std::floor((r.Min.x + r.Max.x) * 0.5f), std::floor((r.Min.y + r.Max.y) * 0.5f));
            float half = std::floor((r.GetHeight() - 6 * s) * 0.5f / s) * s;
            if (kind == 1) Triangle(dl, c, half, false, p.dark);
            else if (kind == 2) Triangle(dl, c, half, true, p.dark);
            else {
                Triangle(dl, ImVec2(c.x, c.y - half * 0.5f - s), half * 0.6f, true, p.dark);
                Triangle(dl, ImVec2(c.x, c.y + half * 0.5f + s), half * 0.6f, false, p.dark);
            }
        }
        Rect1(dl, ImVec2(r.Min.x - s, r.Min.y), ImVec2(r.Max.x, r.Max.y), p.dark);
    } else {
        if (hovered) dl->AddRectFilled(r.Min, r.Max, IM_COL32(255, 255, 255, 60), 3.0f);
        ImU32 c = p.title_active_text;
        ImVec2 m = r.GetCenter();
        float h = r.GetHeight() * 0.22f;
        if (kind == 0) dl->AddCircleFilled(m, h * 0.7f, c);
        else if (kind == 1) dl->AddLine(ImVec2(m.x - h, m.y + h * 0.5f), ImVec2(m.x + h, m.y + h * 0.5f), c, 1.5f);
        else dl->AddRect(ImVec2(m.x - h, m.y - h), ImVec2(m.x + h, m.y + h), c, 1.0f, 0, 1.5f);
    }
    return pressed;
}

bool MdiBegin(const char* title, bool* open, MdiState& st, ImVec2 default_pos, ImVec2 default_size, ImRect ws,
              ImGuiWindowFlags flags) {
    ImGuiContext& g = *ImGui::GetCurrentContext();
    if (g_icon_frame != g.FrameCount) {
        g_icon_frame = g.FrameCount;
        g_icon_slot = 0;
    }
    if (open && !*open) return false;
    const Palette& p = pal();
    if (st.minimized) {   // an icon at the bottom of the workspace
        float s = px(1), cell = 84 * s;
        int slot = g_icon_slot++;
        ImGui::SetNextWindowPos(ImVec2(ws.Min.x + px(4) + static_cast<float>(slot) * cell, ws.Max.y - 62 * s));
        ImGui::SetNextWindowSize(ImVec2(cell, 58 * s));
        ImGui::PushStyleColor(ImGuiCol_WindowBg, IM_COL32(0, 0, 0, 0));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0);
        std::string id = std::string("##icon_") + title;
        ImGui::Begin(id.c_str(), nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                                              ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus);
        bool dbl = false;
        std::string vis(title, ImGui::FindRenderedTextEnd(title));
        ImGui::PushID(title);
        IconButton(vis.c_str(), Icon::Board, &dbl);
        ImGui::PopID();
        if (dbl) st.minimized = false;
        ImGui::End();
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();
        return false;
    }
    if (st.maximized) {
        ImGui::SetNextWindowPos(ws.Min);
        ImGui::SetNextWindowSize(ws.GetSize());
        flags |= ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize;
    } else if (st.place) {
        ImGui::SetNextWindowPos(ImVec2(ws.Min.x + st.place_pos.x, ws.Min.y + st.place_pos.y));
        ImGui::SetNextWindowSize(st.place_size);
        st.place = false;
    } else {
        ImGui::SetNextWindowPos(ImVec2(ws.Min.x + default_pos.x, ws.Min.y + default_pos.y), ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowSize(default_size, ImGuiCond_FirstUseEver);
    }
    if (st.focus) {
        ImGui::SetNextWindowFocus();
        st.focus = false;
    }
    float fw = frame_w(), th = title_h();
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(fw, fw));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, is311() ? p.face : p.window);
    bool vis = ImGui::Begin(title, nullptr,
                            ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoScrollbar |
                                ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoSavedSettings |
                                (flags & (ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_MenuBar)));
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(2);
    ImGuiWindow* w = ImGui::GetCurrentWindow();
    g_mdi.push_back({w, &st, title, open});
    if (!vis) return true;   // MdiEnd still to be called
    bool focused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
    // Ctrl+F4 closes the active window (also with its system menu open), not behind a modal dialog
    if (focused && open && !ImGui::GetTopMostPopupModal() && ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_F4)) {
        actionlog::write("key", "Ctrl+F4");
        *open = false;
    }
    ImRect wr = w->Rect();
    ImRect tr(ImVec2(wr.Min.x + fw, wr.Min.y + fw), ImVec2(wr.Max.x - fw, wr.Min.y + fw + th));
    ImDrawList* dl = w->DrawList;
    ImGui::PushClipRect(wr.Min, wr.Max, false);
    dl->AddRectFilled(tr.Min, tr.Max, focused ? p.title_active : p.title_inactive);
    float s = px(1);
    if (is311()) dl->AddRectFilled(ImVec2(tr.Min.x, tr.Max.y - s), tr.Max, p.dark);
    // boxes
    float bw = th;
    ImRect sys(tr.Min, ImVec2(tr.Min.x + bw, tr.Max.y - (is311() ? s : 0)));
    ImRect mx(ImVec2(tr.Max.x - bw, tr.Min.y), ImVec2(tr.Max.x, tr.Max.y - (is311() ? s : 0)));
    ImRect mn(ImVec2(mx.Min.x - bw, tr.Min.y), ImVec2(mx.Min.x, mx.Max.y));
    ImGui::PushID("##mdi");
    if (BoxButton(ImGui::GetID("sys"), sys, 0)) ImGui::OpenPopup("sysmenu");
    if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(0) && open) *open = false;
    if (BoxButton(ImGui::GetID("min"), mn, 1)) st.minimized = true;
    if (BoxButton(ImGui::GetID("max"), mx, st.maximized ? 3 : 2)) st.maximized = !st.maximized;
    if (ImGui::BeginPopup("sysmenu")) {
        if (MenuItem(afe::tr("sys.restore").c_str(), nullptr, false, st.maximized)) st.maximized = false;
        if (MenuItem(afe::tr("sys.minimize").c_str())) st.minimized = true;
        if (MenuItem(afe::tr("sys.maximize").c_str(), nullptr, false, !st.maximized)) st.maximized = true;
        ImGui::Separator();
        if (MenuItem(afe::tr("dlg.close").c_str(), "Ctrl+F4", false, open != nullptr) && open) *open = false;
        ImGui::EndPopup();
    }
    ImGui::PopID();
    // title text, centred between the boxes
    std::string vt(title, ImGui::FindRenderedTextEnd(title));
    ImVec2 ts = ImGui::CalcTextSize(vt.c_str());
    float l = sys.Max.x + px(4), r = mn.Min.x - px(4);
    ImVec2 tp(std::floor(std::max(l, (l + r - ts.x) * 0.5f)), std::floor((tr.Min.y + tr.Max.y - (is311() ? s : 0) - ts.y) * 0.5f));
    ImGui::PushFont(fonts().bold);
    ImVec4 clip(l, tr.Min.y, r, tr.Max.y);
    dl->AddText(nullptr, 0, tp, focused ? p.title_active_text : p.title_inactive_text, vt.c_str(), nullptr, 0, &clip);
    ImGui::PopFont();
    ImGui::PopClipRect();
    // double click on the title: maximise / restore
    if (ImGui::IsMouseHoveringRect(ImVec2(l, tr.Min.y), ImVec2(r, tr.Max.y)) && ImGui::IsWindowHovered() &&
        ImGui::IsMouseDoubleClicked(0))
        st.maximized = !st.maximized;
    // client area
    ImGui::SetCursorScreenPos(ImVec2(tr.Min.x, tr.Max.y));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, p.window);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(px(6), px(6)));
    ImGui::BeginChild("##client", ImVec2(tr.GetWidth(), wr.Max.y - fw - tr.Max.y), ImGuiChildFlags_AlwaysUseWindowPadding,
                      flags & ~(ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize));
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor();
    return true;
}

void MdiEnd() {
    ImGui::EndChild();
    MdiFrame f = g_mdi.back();
    g_mdi.pop_back();
    ImGuiWindow* w = f.outer;
    if (w->Active && !w->Hidden) {
        const Palette& p = pal();
        ImDrawList* dl = w->DrawList;
        ImRect r = w->Rect();
        ImGui::PushClipRect(r.Min, r.Max, false);
        float s = px(1);
        if (is311()) {
            // black outline, grey band (3), black inner line; corner notches mark the resize zones
            Rect1(dl, r.Min, r.Max, p.dark);
            float fw = frame_w();
            Rect1(dl, ImVec2(r.Min.x + fw - s, r.Min.y + fw - s), ImVec2(r.Max.x - fw + s, r.Max.y - fw + s), p.dark);
            float n = title_h() + fw;
            dl->AddRectFilled(ImVec2(r.Min.x, r.Min.y + n), ImVec2(r.Min.x + fw, r.Min.y + n + s), p.dark);
            dl->AddRectFilled(ImVec2(r.Max.x - fw, r.Min.y + n), ImVec2(r.Max.x, r.Min.y + n + s), p.dark);
            dl->AddRectFilled(ImVec2(r.Min.x, r.Max.y - n), ImVec2(r.Min.x + fw, r.Max.y - n + s), p.dark);
            dl->AddRectFilled(ImVec2(r.Max.x - fw, r.Max.y - n), ImVec2(r.Max.x, r.Max.y - n + s), p.dark);
            dl->AddRectFilled(ImVec2(r.Min.x + n, r.Min.y), ImVec2(r.Min.x + n + s, r.Min.y + fw), p.dark);
            dl->AddRectFilled(ImVec2(r.Max.x - n, r.Min.y), ImVec2(r.Max.x - n + s, r.Min.y + fw), p.dark);
            dl->AddRectFilled(ImVec2(r.Min.x + n, r.Max.y - fw), ImVec2(r.Min.x + n + s, r.Max.y), p.dark);
            dl->AddRectFilled(ImVec2(r.Max.x - n, r.Max.y - fw), ImVec2(r.Max.x - n + s, r.Max.y), p.dark);
        } else {
            dl->AddRect(r.Min, r.Max, p.frame, ImGui::GetStyle().WindowRounding);
        }
        ImGui::PopClipRect();
    }
    ImGui::End();
}

// ====================================================================== dialogs
// The chrome (frame band, title bar) is drawn right after the popup begins, so it lies
// under the content; the window rect is the one of the previous frame (auto-resize),
// which is the final one after the first frame.
static int g_dlg_depth = 0;

bool BeginDialog(const char* title, bool* open, DlgIcon icon) {
    const Palette& p = pal();
    float th = title_h(), fw = frame_w(), s = px(1);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(fw + px(8), fw + th + px(8)));
    ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_PopupBg, p.window);
    ImGui::PushStyleColor(ImGuiCol_ModalWindowDimBg, is311() ? IM_COL32(0, 0, 0, 0) : IM_COL32(20, 24, 30, 60));
    ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    bool r = ImGui::BeginPopupModal(title, open, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_AlwaysAutoResize |
                                                     ImGuiWindowFlags_NoSavedSettings);
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(2);
    if (!r) return false;
    ++g_dlg_depth;
    ImGuiWindow* w = ImGui::GetCurrentWindow();
    ImDrawList* dl = w->DrawList;
    ImRect wr = w->Rect();
    ImRect tr(ImVec2(wr.Min.x + fw, wr.Min.y + fw), ImVec2(wr.Max.x - fw, wr.Min.y + fw + th));
    ImGui::PushClipRect(wr.Min, wr.Max, false);
    if (is311()) {
        // black outline, grey band, black inner line (a dialog frame has no resize notches)
        dl->AddRectFilled(wr.Min, ImVec2(wr.Max.x, tr.Max.y), p.face);
        dl->AddRectFilled(ImVec2(wr.Min.x, tr.Max.y), ImVec2(wr.Min.x + fw, wr.Max.y), p.face);
        dl->AddRectFilled(ImVec2(wr.Max.x - fw, tr.Max.y), wr.Max, p.face);
        dl->AddRectFilled(ImVec2(wr.Min.x, wr.Max.y - fw), wr.Max, p.face);
        Rect1(dl, wr.Min, wr.Max, p.dark);
        Rect1(dl, ImVec2(wr.Min.x + fw - s, wr.Min.y + fw - s), ImVec2(wr.Max.x - fw + s, wr.Max.y - fw + s), p.dark);
        dl->AddRectFilled(tr.Min, ImVec2(tr.Max.x, tr.Max.y - s), p.title_active);
        dl->AddRectFilled(ImVec2(tr.Min.x, tr.Max.y - s), tr.Max, p.dark);
    } else {
        dl->AddRectFilled(tr.Min, tr.Max, p.title_active, ImGui::GetStyle().PopupRounding, ImDrawFlags_RoundCornersTop);
        dl->AddRect(wr.Min, wr.Max, p.frame, ImGui::GetStyle().PopupRounding);
    }
    std::string vt(title, ImGui::FindRenderedTextEnd(title));
    ImGui::PushFont(fonts().bold);
    ImVec2 ts = ImGui::CalcTextSize(vt.c_str());
    dl->AddText(ImVec2(std::floor((tr.Min.x + tr.Max.x - ts.x) * 0.5f), std::floor((tr.Min.y + tr.Max.y - (is311() ? s : 0) - ts.y) * 0.5f)),
                p.title_active_text, vt.c_str());
    ImGui::PopFont();
    ImGui::PopClipRect();
    if (icon != DlgIcon::None) {
        ImVec2 at = ImGui::GetCursorScreenPos();
        float sz = px(32);
        ImU32 col = icon == DlgIcon::Warn ? rgb(255, 255, 0) : rgb(255, 255, 255);
        if (is311()) {
            dl->AddRectFilled(at, ImVec2(at.x + sz, at.y + sz), col);
            Rect1(dl, at, ImVec2(at.x + sz, at.y + sz), p.dark);
        } else {
            dl->AddCircleFilled(ImVec2(at.x + sz * 0.5f, at.y + sz * 0.5f), sz * 0.5f, icon == DlgIcon::Warn ? p.accent_warn : p.highlight);
        }
        const char* ch = icon == DlgIcon::Info ? "i" : icon == DlgIcon::Warn ? "!" : "?";
        ImGui::PushFont(fonts().bold);
        ImVec2 cs = ImGui::CalcTextSize(ch);
        dl->AddText(ImVec2(std::floor(at.x + (sz - cs.x) * 0.5f), std::floor(at.y + (sz - cs.y) * 0.5f)),
                    is311() ? (icon == DlgIcon::Info ? p.highlight : p.dark) : p.highlight_text, ch);
        ImGui::PopFont();
        ImGui::Dummy(ImVec2(sz, sz));
        ImGui::SameLine(0, px(12));
    }
    ImGui::BeginGroup();
    return true;
}

void EndDialog() {
    ImGui::EndGroup();
    --g_dlg_depth;
    ImGui::EndPopup();
}


// ---------------------------------------------------------------- action log (debug)
// The public widgets: the implementations above plus one line in the action log per
// click (actionlog.hpp; nothing when the log is off).
namespace {
void act(const char* kind, const char* label) {
    if (actionlog::enabled()) actionlog::write(kind, actionlog::label(label));
}
}  // namespace

bool Button(const char* label, ImVec2 size, bool is_default, bool enabled) {
    bool r = button_impl(label, size, is_default, enabled);
    if (r) act("button", label);
    return r;
}
bool Checkbox(const char* label, bool* v, bool enabled) {
    bool r = checkbox_impl(label, v, enabled);
    if (r && actionlog::enabled()) actionlog::write("check", actionlog::label(label) + (*v ? " = on" : " = off"));
    return r;
}
bool Radio(const char* label, bool active, bool enabled) {
    bool r = radio_impl(label, active, enabled);
    if (r) act("radio", label);
    return r;
}
bool Selectable(const char* label, bool selected, ImGuiSelectableFlags flags, ImVec2 size) {
    bool r = selectable_impl(label, selected, flags, size);
    if (r) act("select", label);
    return r;
}
bool MenuItem(const char* label, const char* shortcut, bool selected, bool enabled) {
    bool r = menu_item_impl(label, shortcut, selected, enabled);
    if (r) act("menu", label);
    return r;
}
bool MenuItem(const char* label, const char* shortcut, bool* p_selected, bool enabled) {
    bool r = menu_item_impl(label, shortcut, p_selected, enabled);
    if (r && actionlog::enabled())
        actionlog::write("menu", actionlog::label(label) + (p_selected ? (*p_selected ? " = on" : " = off") : ""));
    return r;
}
bool IconButton(const char* label, Icon icon, bool* double_clicked) {
    bool dbl = false;
    bool r = icon_button_impl(label, icon, &dbl);
    if (dbl) act("icon", label);
    if (double_clicked) *double_clicked = dbl;
    return r;
}

}  // namespace afeui::skin
