// app.cpp - see app.hpp
#include "app/app.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>

#include "afe/bench.hpp"
#include "afe/functions.hpp"
#include "afe/procedure.hpp"
#include "afe/regmap.hpp"
#include "afe/rxdecode.hpp"
#include "app/actionlog.hpp"
#include "implot.h"
#include "ui/windows.hpp"

namespace fs = std::filesystem;

namespace afeui {

using ui::fmt;

// ====================================================================== dialog state
struct App::Pending {
    struct Msg {
        std::string title, text;
        skin::DlgIcon icon;
    };
    std::vector<Msg> msgs;
    // function parameter form
    bool fn_open = false;
    std::string fn_role, fn;
    std::vector<std::string> fn_vals;
    // connect
    bool con_open = false;
    int con_idx = 0;
    int con_kind = 0;   // 0 emulator, 1 serial, 2 TCP
    char con_port[128] = "";
    char con_serial[64] = "";
    int con_baud = 0;   // 0: 921600, 1: 115200
    int con_seed = 1;
    float con_ppm = 0;
    std::vector<afe::PortInfo> ports;
    std::vector<std::string> map_warn;
    // profiles (C8)
    bool prof_open = false, prof_save = true;
    char prof_path[512] = "";
    bool prof_blocks[4] = {true, true, true, true};
    struct ProfState {
        std::mutex m;
        afe::Json diff, prof;
        std::string status;
    };
    std::shared_ptr<ProfState> prof = std::make_shared<ProfState>();
    // path input
    bool path_open = false;
    std::string path_title;
    char path_buf[512] = "";
    std::function<void(const std::string&)> path_done;
    // about
    bool about_open = false;
    // prompts: answered ids, so a dialog is not shown again before the worker clears it
    std::array<int, 2> answered{0, 0};
    std::array<char[32], 2> measure_buf{};
    std::array<int, 2> seen_error{0, 0};
};

// ====================================================================== construction
App::App(Options o) : opt(std::move(o)), p_(std::make_unique<Pending>()) {
    ui::reset_state();
    load_settings();
    std::string caldir = opt.outdir.empty() ? "" : opt.outdir + "/calib";
    for (int i = 0; i < 2; ++i) {
        boards[static_cast<std::size_t>(i)] = std::make_unique<BoardWorker>(i ? "B" : "A", opt.threaded, opt.outdir, caldir);
        auto& b = *boards[static_cast<std::size_t>(i)];
        b.poll_interval = settings.poll_s;
        b.verify_writes = settings.verify;
        b.auto_switch_emulator = settings.auto_switch;
        b.emulator_answers = settings.emu_answers;
        b.set_serial(settings.serial[static_cast<std::size_t>(i)]);
    }
#ifndef NDEBUG
    opt.debug = true;   // a Debug build always records
#endif
    if (opt.debug || settings.debug_log) set_action_log(true);
    apply_lang(settings.lang);
    apply_skin(settings.skin, settings.scale);
    open_main_groups();
}

void App::set_action_log(bool on) {
    if (!on) {
        if (actionlog::enabled()) actionlog::write("log", "off (Options)");
        actionlog::stop();
        return;
    }
    if (actionlog::enabled() || opt.log_dir.empty()) return;
    if (actionlog::start(actionlog::new_file(opt.log_dir)))
        actionlog::write("log", "on: language " + settings.lang + ", scale " + std::to_string(settings.scale) +
                                    (opt.debug ? ", --debug" : ""));
}

App::~App() {
    save_settings();
    for (auto& b : boards) b.reset();
}

bool App::take_font_changed() {
    bool r = font_changed_;
    font_changed_ = false;
    return r;
}

void App::apply_skin(skin::Kind k, int scale) {
    settings.skin = k;
    settings.scale = std::clamp(scale, 1, 4);
    if (skin::apply(k, settings.scale, opt.font_dir)) font_changed_ = true;
    ImPlotStyle& ps = ImPlot::GetStyle();
    ps = ImPlotStyle();
    if (k == skin::Kind::Win311) {
        ImPlot::StyleColorsLight(&ps);
        ps.Colors[ImPlotCol_FrameBg] = ImVec4(1, 1, 1, 1);
        ps.Colors[ImPlotCol_PlotBg] = ImVec4(1, 1, 1, 1);
        ps.Colors[ImPlotCol_PlotBorder] = ImVec4(0, 0, 0, 1);
        ps.Colors[ImPlotCol_AxisGrid] = ImVec4(0.75f, 0.75f, 0.75f, 1);
        ps.MinorAlpha = 0.0f;
    } else {
        ImPlot::StyleColorsLight(&ps);
    }
    ps.PlotBorderSize = static_cast<float>(settings.scale);
    ps.MajorTickSize = ps.MinorTickSize = ps.MajorGridSize = ps.MinorGridSize = ImVec2(skin::px(1), skin::px(1));
    ps.MajorTickLen = ImVec2(skin::px(6), skin::px(6));
    ps.MinorTickLen = ImVec2(skin::px(3), skin::px(3));
    ps.PlotPadding = ImVec2(skin::px(6), skin::px(6));
    ps.LabelPadding = ImVec2(skin::px(4), skin::px(2));
    ps.PlotMinSize = ImVec2(skin::px(200), skin::px(120));
}

void App::request_skin(skin::Kind k, int scale) {
    actionlog::write("skin", std::string(k == skin::Kind::Modern ? "modern" : "win311") + " x" + std::to_string(scale));
    skin_pending_ = true;
    skin_req_ = k;
    scale_req_ = scale;
}

void App::end_frame() {
    if (ImGui::GetFrameCount() % 60 == 0) log_lang_gaps();
    if (!lang_req_.empty()) {
        std::string code;
        std::swap(code, lang_req_);
        apply_lang(code);
    }
    if (!skin_pending_) return;
    skin_pending_ = false;
    apply_skin(skin_req_, scale_req_);
}

void App::request_lang(const std::string& code) {
    actionlog::write("language", code);
    lang_req_ = code;
}

// texts shown in English (no translation) or with no text at all: once each into the
// session logs (SOFTWARE_PLAN.md section 7: missing keys fall back to English, logged)
void App::log_lang_gaps() {
    auto L = afe::current_lang();
    if (!L) return;
    std::vector<std::string> gaps = L->fallbacks();
    for (const auto& m : L->missing()) gaps.push_back(m);
    for (const auto& g : gaps) {
        if (!lang_logged_.insert(L->code + ":" + g).second) continue;
        for (auto& b : boards) b->note(tr("log.no_translation", {L->code, g}));
    }
}

void App::apply_lang(const std::string& code) {
    try {
        afe::set_current_lang(std::make_shared<const afe::Lang>(afe::Lang::load(code)));
        settings.lang = code;
    } catch (const std::exception& e) {
        if (code != "en") {
            message(tr("menu.language"), tr("msg.lang_failed", {code, e.what()}), skin::DlgIcon::Warn);
            apply_lang("en");
        }
    }
}

double App::now() const { return snap[static_cast<std::size_t>(active)].t_now; }

std::string App::capture_dir() const { return opt.outdir.empty() ? std::string(".") : opt.outdir + "/captures"; }

// ====================================================================== settings
void App::load_settings() {
    if (opt.settings_path.empty() || !fs::exists(opt.settings_path)) return;
    try {
        afe::Json j = afe::Json::load(opt.settings_path);
        settings.skin = j.get_string("skin", "win311") == "modern" ? skin::Kind::Modern : skin::Kind::Win311;
        settings.scale = static_cast<int>(j.get_int("scale", 1));
        settings.poll_s = j.get_double("poll_s", 0.2);
        if (const auto* v = j.find("verify")) settings.verify = v->as_bool();
        if (const auto* v = j.find("auto_switch")) settings.auto_switch = v->as_bool();
        if (const auto* v = j.find("emu_answers")) settings.emu_answers = v->as_bool();
        if (const auto* v = j.find("debug_log")) settings.debug_log = v->as_bool();
        settings.lang = j.get_string("lang", "en");
        if (const auto* bs = j.find("boards"))
            for (std::size_t i = 0; i < 2 && i < bs->size(); ++i) {
                const afe::Json& b = (*bs)[i];
                Connection& c = settings.conn[i];
                std::string k = b.get_string("kind", "none");
                c.kind = k == "emulator" ? Connection::Kind::Emulator : k == "serial" ? Connection::Kind::Serial
                         : k == "tcp"    ? Connection::Kind::Tcp
                                         : Connection::Kind::None;
                c.port = b.get_string("port", "");
                c.baud = b.get_double("baud", 921600);
                c.seed = static_cast<int>(b.get_int("seed", static_cast<std::int64_t>(i) + 1));
                c.ppm = b.get_double("ppm", 0);
                settings.serial[i] = b.get_string("serial", settings.serial[i]);
            }
    } catch (const std::exception&) {
        // a broken settings file: defaults
    }
}

void App::save_settings() const {
    if (opt.settings_path.empty()) return;
    afe::Json j = afe::Json::object();
    j["skin"] = settings.skin == skin::Kind::Modern ? "modern" : "win311";
    j["scale"] = settings.scale;
    j["poll_s"] = settings.poll_s;
    j["verify"] = settings.verify;
    j["auto_switch"] = settings.auto_switch;
    j["emu_answers"] = settings.emu_answers;
    j["debug_log"] = settings.debug_log;
    j["lang"] = settings.lang;
    afe::Json bs = afe::Json::array();
    for (std::size_t i = 0; i < 2; ++i) {
        const Connection& c = settings.conn[i];
        afe::Json b = afe::Json::object();
        b["kind"] = c.kind == Connection::Kind::Emulator ? "emulator" : c.kind == Connection::Kind::Serial ? "serial"
                    : c.kind == Connection::Kind::Tcp    ? "tcp"
                                                         : "none";
        b["port"] = c.port;
        b["baud"] = c.baud;
        b["seed"] = c.seed;
        b["ppm"] = c.ppm;
        b["serial"] = settings.serial[i];
        bs.push_back(b);
    }
    j["boards"] = bs;
    try {
        fs::path p(opt.settings_path);
        if (p.has_parent_path()) fs::create_directories(p.parent_path());
        std::ofstream(opt.settings_path) << j.dump(2) << "\n";
    } catch (const std::exception&) {
    }
}

// ====================================================================== boards
void App::connect(int idx, const Connection& c) {
    settings.conn[static_cast<std::size_t>(idx)] = c;
    boards[static_cast<std::size_t>(idx)]->connect(c);
    save_settings();
}

void App::run_function(const std::string& role, const std::string& fn, const afe::Json& args, const std::string& label) {
    board(role).post(label.empty() ? fn : label, [fn, args](BoardCtx& c) {
        afe::ResultPtr r = afe::run_action(c.s(), fn, args);
        c.result(r);
    });
}

void App::run_procedure(const std::string& role, const std::string& pid) {
    board(role).post("procedure " + pid, [pid](BoardCtx& c) {
        afe::ProcedureRunner pr(c.s(), !c.s().outdir.empty());
        afe::Run run = pr.run(pid, "", {}, false, [&c](const afe::Json& st) { c.info("step " + st.get_string("id", "?")); });
        auto r = std::make_shared<afe::Result>("Q1", run.proc.get_string("title", pid), std::nullopt, c.s().board_label,
                                               afe::Json::object(), std::vector<std::string>{"step", "status", "verdict", "note"});
        for (const auto& [id, e] : run.steps.as_object()) {
            std::string verdict;
            if (const auto* vs = e.find("verdicts"))
                for (std::size_t i = 0; i < vs->size(); ++i) {
                    std::string v = (*vs)[i].get_string("verdict", "");
                    if (afe::verdict_order(v) > afe::verdict_order(verdict)) verdict = v;
                }
            r->add({id, e.get_string("status", ""), verdict, e.get_string("note", "")});
        }
        std::string sum = run.summary();
        std::size_t a = 0;
        while (a < sum.size()) {
            std::size_t b = sum.find('\n', a);
            if (b == std::string::npos) b = sum.size();
            if (b > a) r->note(sum.substr(a, b - a));
            a = b + 1;
        }
        r->derive("verdict", run.verdict());
        if (!run.path.empty()) r->path = run.path;
        c.result(r);
    });
}

// ====================================================================== windows
Window* App::find(const std::string& id) {
    for (auto& w : windows)
        if (w->id == id) return w.get();
    return nullptr;
}

Window* App::show(std::unique_ptr<Window> w) {
    if (Window* e = find(w->id)) {
        actionlog::write(e->open ? "focus" : "reopen", e->id);
        e->open = true;
        e->st.minimized = false;
        e->st.focus = true;
        return e;
    }
    // cascade new windows from the top left of the workspace
    int n = static_cast<int>(std::count_if(windows.begin(), windows.end(), [](const auto& x) { return x->open && x->id.rfind("group:", 0) != 0; }));
    float step = ImGui::GetFontSize() + skin::px(8);
    w->default_pos = ImVec2(skin::px(8) + step * static_cast<float>(n % 8), skin::px(8) + step * static_cast<float>(n % 8));
    if (w->id.rfind("group:", 0) == 0) w->default_pos = w->id == "group:main" ? ImVec2(skin::px(8), skin::px(8)) : ImVec2(skin::px(8), skin::px(230));
    w->st.focus = true;
    actionlog::write("open", w->id);
    windows.push_back(std::move(w));   // never inside the frame's loop over windows: it indexes
    return windows.back().get();
}

void App::open_block(const std::string& role, const std::string& block) { show(ui::make_block_window(role, block)); }
void App::open_console(const std::string& role) { show(ui::make_console(role)); }
void App::open_log(const std::string& role) { show(ui::make_log(role)); }
void App::open_dashboard() { show(ui::make_dashboard()); }
void App::open_functions(const std::string& role) { show(ui::make_functions(role)); }
void App::open_packet_editor(const std::string& role) { show(ui::make_packet_editor(role)); }
void App::open_capture(const std::string& role, const std::vector<std::uint32_t>& words, const afe::Json& meta, const std::string& name) {
    show(ui::make_capture(role, words, meta, name, ++result_seq));
}
void App::open_result(const std::string& role, const afe::ResultPtr& r) { show(ui::make_result(role, r, ++result_seq)); }
void App::open_help(const std::string& page) {
    if (Window* w = find("help")) ui::help_go(w, page);
    show(ui::make_help(page));
}
void App::open_runner(const std::string& role, const std::string& pid) { show(ui::make_runner(role, pid)); }
void App::open_calibration(const std::string& role) { show(ui::make_calibration(role)); }
void App::show_document(const std::string& title, const std::string& path) {
    if (open_document) open_document(path);
    else message(title, tr("msg.written", {path}), skin::DlgIcon::Info);
}
void App::open_main_groups() {
    show(ui::make_group_main());
    show(ui::make_group_procedures());
}

// after a window has gone: the one used last becomes active (ImGui alone would pick any
// window, e.g. the status bar, and the next Ctrl+F4 would find no active window)
void App::activate_last() {
    Window* last = nullptr;
    int order = -1;
    for (auto& w : windows) {
        if (w->st.focus) return;   // a new window takes the focus anyway
        if (!w->open || w->st.minimized) continue;
        const ImGuiWindow* iw = ImGui::FindWindowByName(("###" + w->id).c_str());
        if (iw && iw->FocusOrder > order) {
            order = iw->FocusOrder;
            last = w.get();
        }
    }
    if (last) last->st.focus = true;
}

void App::cascade() {
    float step = ImGui::GetFontSize() + skin::px(8);
    int i = 0;
    for (auto& w : windows) {
        if (!w->open || w->st.minimized) continue;
        w->st.maximized = false;
        w->st.place = true;
        w->st.place_pos = ImVec2(step * static_cast<float>(i), step * static_cast<float>(i));
        w->st.place_size = w->default_size();
        w->st.focus = true;
        ++i;
    }
}

void App::tile() {
    std::vector<Window*> v;
    for (auto& w : windows)
        if (w->open && !w->st.minimized) v.push_back(w.get());
    if (v.empty()) return;
    int n = static_cast<int>(v.size());
    int cols = static_cast<int>(std::ceil(std::sqrt(static_cast<double>(n))));
    int rows = (n + cols - 1) / cols;
    ImVec2 ws = workspace.GetSize();
    for (int i = 0; i < n; ++i) {
        int r = i / cols, c = i % cols;
        int in_row = r == rows - 1 ? n - r * cols : cols;
        float w = std::floor(ws.x / static_cast<float>(in_row)), h = std::floor(ws.y / static_cast<float>(rows));
        v[static_cast<std::size_t>(i)]->st.maximized = false;
        v[static_cast<std::size_t>(i)]->st.place = true;
        v[static_cast<std::size_t>(i)]->st.place_pos = ImVec2(w * static_cast<float>(c), h * static_cast<float>(r));
        v[static_cast<std::size_t>(i)]->st.place_size = ImVec2(w, h);
    }
}

void App::arrange_icons() {
    // minimised windows line up along the bottom by themselves (skin::MdiBegin)
}

// ====================================================================== dialogs (requests)
void App::message(const std::string& title, const std::string& text, skin::DlgIcon icon) {
    p_->msgs.push_back({title, text, icon});
}

void App::ask_function(const std::string& role, const std::string& fn) {
    const auto* sp = ui::function_spec(fn);
    if (!sp) {
        run_function(role, fn, afe::Json::object(), fn);
        return;
    }
    p_->fn_open = true;
    p_->fn_role = role;
    p_->fn = fn;
    p_->fn_vals.clear();
    for (const auto& prm : sp->params) p_->fn_vals.push_back(prm[2]);
}

void App::ask_connect(int idx) {
    Pending& p = *p_;
    p.con_open = true;
    p.con_idx = idx;
    const Connection& c = settings.conn[static_cast<std::size_t>(idx)];
    p.con_kind = c.kind == Connection::Kind::Serial ? 1 : c.kind == Connection::Kind::Tcp ? 2 : 0;
    std::snprintf(p.con_port, sizeof p.con_port, "%s", c.port.c_str());
    std::snprintf(p.con_serial, sizeof p.con_serial, "%s", settings.serial[static_cast<std::size_t>(idx)].c_str());
    p.con_baud = c.baud == 115200 ? 1 : 0;
    p.con_seed = c.seed ? c.seed : idx + 1;
    p.con_ppm = static_cast<float>(c.ppm);
    p.ports = afe::list_ports();   // C1 (SetupAPI; empty on other systems)
    p.map_warn.clear();
    if (!opt.boardmap_path.empty()) {   // C11
        afe::BoardMap m(opt.boardmap_path);
        auto [roles, warn] = m.resolve(p.ports);
        p.map_warn = warn;
        auto it = roles.find(idx ? "B" : "A");
        if (it != roles.end() && p.con_kind == 1) std::snprintf(p.con_port, sizeof p.con_port, "%s", it->second.c_str());
    }
}

void App::ask_profile(bool save) {
    p_->prof_open = true;
    p_->prof_save = save;
    std::lock_guard<std::mutex> lk(p_->prof->m);
    p_->prof->diff = afe::Json();
    p_->prof->status.clear();
    if (!*p_->prof_path)
        std::snprintf(p_->prof_path, sizeof p_->prof_path, "%s/%s.afeprofile", opt.outdir.empty() ? "." : opt.outdir.c_str(),
                      settings.serial[static_cast<std::size_t>(active)].c_str());
}

void App::ask_path(const std::string& title, const std::string& initial, std::function<void(const std::string&)> done, bool save) {
    if (file_dialog) {
        std::string r = file_dialog(save, title, initial);
        if (!r.empty()) done(r);
        return;
    }
    p_->path_open = true;
    p_->path_title = title;
    std::snprintf(p_->path_buf, sizeof p_->path_buf, "%s", initial.c_str());
    p_->path_done = std::move(done);
}

// ====================================================================== frame
void App::take_results() {
    for (int i = 0; i < 2; ++i) {
        std::string role = i ? "B" : "A";
        for (auto& r : boards[static_cast<std::size_t>(i)]->take_results()) {
            open_result(role, r);
            if (!r->words.empty()) open_capture(role, r->words, r->meta, r->func + " " + tx(r->title));
        }
        const BoardSnapshot& s = snap[static_cast<std::size_t>(i)];
        if (s.error_id != p_->seen_error[static_cast<std::size_t>(i)]) {
            p_->seen_error[static_cast<std::size_t>(i)] = s.error_id;
            if (!s.error.empty()) message(tr("msg.board", {role}), s.error, skin::DlgIcon::Warn);
        }
    }
}

void App::frame() {
    actionlog::set_frame(ImGui::GetFrameCount());
    if (!opt.threaded)
        for (auto& b : boards) b->pump(1);
    for (std::size_t i = 0; i < 2; ++i) snap[i] = boards[i]->snapshot();
    take_results();

    ImGuiViewport* vp = ImGui::GetMainViewport();
    float cap_h = opt.caption ? std::floor(ImGui::GetFontSize() + skin::px(7)) : 0.0f;
    float sb_h = std::floor(ImGui::GetFontSize() + skin::px(8));
    const skin::Palette& pal = skin::pal();
    // ---- host window: menu bar + workspace background
    ImGui::SetNextWindowPos(ImVec2(vp->Pos.x, vp->Pos.y + cap_h));
    ImGui::SetNextWindowSize(ImVec2(vp->Size.x, vp->Size.y - cap_h));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, pal.workspace);
    ImGui::Begin("##host", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoBringToFrontOnFocus |
                     ImGuiWindowFlags_MenuBar | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoNavFocus);
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(2);
    menu_bar();
    ImVec2 c0 = ImGui::GetCursorScreenPos();
    workspace = ImRect(c0, ImVec2(vp->Pos.x + vp->Size.x, vp->Pos.y + vp->Size.y - sb_h));
    ImGui::End();
    if (opt.caption) caption_bar(cap_h);

    // ---- MDI children
    // By index, over the windows present at the start: a body may open windows (the desktop
    // icons do), and windows.push_back can reallocate the vector, which left a range-for
    // with a dangling iterator (the crash on opening windows from the icons).  The Window
    // objects themselves stay put (unique_ptr); new windows are drawn from the next frame.
    const std::size_t n_win = windows.size();
    bool left = false;   // a window was closed or minimised in this frame
    for (std::size_t i = 0; i < n_win; ++i) {
        Window* w = windows[i].get();
        if (!w->open) continue;
        const bool shown = !w->st.minimized;
        ImGui::PushID(w->id.c_str());
        std::string t = w->title() + "###" + w->id;
        if (skin::MdiBegin(t.c_str(), &w->open, w->st, w->default_pos, w->default_size(), workspace, w->flags())) {
            if (!w->st.minimized) {
                actionlog::set_context(w->id);
                w->body(*this);
                actionlog::set_context("");
                skin::MdiEnd();
            }
        }
        ImGui::PopID();
        if (!w->open && w->id.rfind("group:", 0) == 0) {   // the groups are the launcher: closing
            w->open = true;                                // minimises them, as in Program Manager
            w->st.minimized = true;
        }
        left = left || (shown && (!w->open || w->st.minimized));
    }
    windows.erase(std::remove_if(windows.begin(), windows.end(),
                                 [](const auto& w) {
                                     bool gone = !w->open && w->id.rfind("group:", 0) != 0;
                                     if (gone) actionlog::write("close", w->id);
                                     return gone;
                                 }),
                  windows.end());
    if (left) activate_last();

    status_bar(vp->Pos.y + vp->Size.y - sb_h, sb_h);
    if (ImGui::IsKeyPressed(ImGuiKey_F1, false)) {
        actionlog::write("key", "F1");
        open_help("index");
    }
    if (!ImGui::GetTopMostPopupModal()) {   // Ctrl+F4: skin::MdiBegin
        if (ImGui::IsKeyChordPressed(ImGuiMod_Shift | ImGuiKey_F4)) {
            actionlog::write("key", "Shift+F4");
            tile();
        }
        if (ImGui::IsKeyChordPressed(ImGuiMod_Shift | ImGuiKey_F5)) {
            actionlog::write("key", "Shift+F5");
            cascade();
        }
    }
    prompts();
    dialogs();
}

// ====================================================================== caption (headless shots)
void App::caption_bar(float h) {
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    ImGuiViewport* vp = ImGui::GetMainViewport();
    const skin::Palette& p = skin::pal();
    ImVec2 a = vp->Pos, b(vp->Pos.x + vp->Size.x, vp->Pos.y + h);
    dl->AddRectFilled(a, b, p.title_active);
    float s = skin::px(1);
    if (skin::kind() == skin::Kind::Win311) {
        dl->AddRectFilled(ImVec2(a.x, b.y - s), b, p.dark);
        // system box and min / max boxes
        dl->AddRectFilled(a, ImVec2(a.x + h, b.y - s), p.face);
        dl->AddRectFilled(ImVec2(a.x + skin::px(3), a.y + std::floor(h * 0.5f) - s), ImVec2(a.x + h - skin::px(3), a.y + std::floor(h * 0.5f) + 2 * s), p.dark);
        dl->AddRectFilled(ImVec2(a.x + h - s, a.y), ImVec2(a.x + h, b.y), p.dark);
        for (int k = 0; k < 2; ++k) {
            float x1 = b.x - static_cast<float>(k) * h, x0 = x1 - h;
            dl->AddRectFilled(ImVec2(x0, a.y), ImVec2(x1, b.y - s), p.face);
            skin::Bevel(dl, ImVec2(x0, a.y), ImVec2(x1 - s, b.y - s), false, 1);
            dl->AddRectFilled(ImVec2(x0 - s, a.y), ImVec2(x0, b.y), p.dark);
            float cx = std::floor((x0 + x1) * 0.5f), cy = std::floor((a.y + b.y) * 0.5f);
            int rows = static_cast<int>(std::floor((h - 8 * s) * 0.5f / s));
            for (int r = 0; r < rows; ++r) {
                float w = static_cast<float>(rows - r) * s;
                float y = k == 1 ? cy + static_cast<float>(r - rows / 2) * s : cy + static_cast<float>(rows / 2 - r) * s;
                dl->AddRectFilled(ImVec2(cx - w + s, y), ImVec2(cx + w, y + s), p.dark);
            }
        }
    }
    int nb = (snap[0].link != LinkState::Closed) + (snap[1].link != LinkState::Closed);
    std::string t = tr("app.title") + (nb ? " - " + tr_n("app.boards", nb, {nb}) : std::string());
    ImGui::PushFont(skin::fonts().bold);
    ImVec2 ts = ImGui::CalcTextSize(t.c_str());
    dl->AddText(ImVec2(std::floor((a.x + b.x - ts.x) * 0.5f), std::floor((a.y + b.y - s - ts.y) * 0.5f)), p.title_active_text, t.c_str());
    ImGui::PopFont();
}

// ====================================================================== menu bar
void App::menu_bar() {
    if (!ImGui::BeginMenuBar()) return;
    std::string r = active_role();
    const BoardSnapshot& s = snapshot(r);
    if (skin::BeginMenu(tr("menu.file").c_str())) {
        if (skin::MenuItem(tr("menu.connect_a").c_str())) ask_connect(0);
        if (skin::MenuItem(tr("menu.connect_b").c_str())) ask_connect(1);
        if (skin::MenuItem(tr("menu.disconnect", {r}).c_str(), nullptr, false, s.link != LinkState::Closed)) board(r).disconnect();
        ImGui::Separator();
        if (skin::MenuItem(tr("menu.save_profile").c_str(), nullptr, false, s.connected())) ask_profile(true);
        if (skin::MenuItem(tr("menu.load_profile").c_str(), nullptr, false, s.connected())) ask_profile(false);
        if (skin::MenuItem(tr("menu.open_capture").c_str())) {
            App* ap = this;
            ask_path(tr("dlg.open_capture"), capture_dir() + "/", [ap, r](const std::string& path) {
                try {
                    auto [words, meta] = afe::rxdecode::load(path);
                    afe::Json m = afe::Json::object();
                    for (const auto& [k, v] : meta) m[k] = v;
                    ap->open_capture(r, words, m, path);
                } catch (const std::exception& e) {
                    ap->message(tr("dlg.open_capture"), e.what(), skin::DlgIcon::Warn);
                }
            });
        }
        ImGui::Separator();
        if (skin::MenuItem(tr("menu.exit").c_str(), "Alt+F4")) quit = true;
        skin::EndMenu();
    }
    if (skin::BeginMenu(tr("menu.options").c_str())) {
        if (skin::BeginMenu(tr("menu.skin").c_str())) {
            if (skin::MenuItem("Windows 3.11", nullptr, settings.skin == skin::Kind::Win311)) request_skin(skin::Kind::Win311, settings.scale);
            if (skin::MenuItem(tr("menu.skin_modern").c_str(), nullptr, settings.skin == skin::Kind::Modern)) request_skin(skin::Kind::Modern, settings.scale);
            skin::EndMenu();
        }
        if (skin::BeginMenu(tr("menu.scale").c_str())) {
            for (int k = 1; k <= 3; ++k)
                if (skin::MenuItem(fmt("%d00 %%", k).c_str(), nullptr, settings.scale == k)) request_skin(settings.skin, k);
            skin::EndMenu();
        }
        if (skin::BeginMenu(tr("menu.language").c_str())) {
            for (const auto& [code, name] : afe::Lang::available())
                if (skin::MenuItem(name.c_str(), nullptr, settings.lang == code)) request_lang(code);
            ImGui::Separator();
            if (skin::MenuItem(tr("menu.lang_pseudo").c_str(), nullptr, settings.lang == "qps")) request_lang("qps");
            skin::EndMenu();
        }
        ImGui::Separator();
        if (skin::MenuItem(tr("menu.verify").c_str(), nullptr, &settings.verify))
            for (auto& b : boards) b->verify_writes = settings.verify;
        if (skin::MenuItem(tr("menu.emu_switch").c_str(), nullptr, &settings.auto_switch))
            for (auto& b : boards) b->auto_switch_emulator = settings.auto_switch;
        if (skin::MenuItem(tr("menu.emu_answers").c_str(), nullptr, &settings.emu_answers))
            for (auto& b : boards) b->emulator_answers = settings.emu_answers;
        ImGui::Separator();
        bool rec = actionlog::enabled();
        if (skin::MenuItem(tr("menu.debug_log").c_str(), nullptr, &rec, !opt.log_dir.empty())) {
            settings.debug_log = rec;
            set_action_log(rec || opt.debug);
        }
        if (rec && skin::MenuItem(tr("menu.debug_log_open").c_str()) && open_document)
            open_document(std::filesystem::path(actionlog::path()).parent_path().string());
        skin::EndMenu();
    }
    if (skin::BeginMenu(tr("menu.board").c_str())) {
        for (int i = 0; i < 2; ++i) {
            const BoardSnapshot& b = snap[static_cast<std::size_t>(i)];
            std::string label = fmt("%s: %s (%s)", i ? "B" : "A", b.serial.c_str(), link_state_name(b.link).c_str());
            if (skin::MenuItem(label.c_str(), nullptr, active == i)) active = i;
        }
        ImGui::Separator();
        if (s.emulator && s.connected()) {
            ImGui::TextDisabled("%s", tr("menu.emu_switches", {r}).c_str());
            for (const char* b : afe::emu::AioBoard::ORDER) {
                int sw = afe::regmap::block(b).sw;
                if (skin::MenuItem(fmt("%d%d  %s", sw >> 1, sw & 1, b).c_str(), nullptr, s.emu_sw == sw)) board(r).emu_switch(sw);
            }
        } else {
            ImGui::TextDisabled("%s", tr("menu.set_switches").c_str());
        }
        skin::EndMenu();
    }
    if (skin::BeginMenu(tr("menu.window").c_str())) {
        if (skin::MenuItem(tr("menu.cascade").c_str(), "Shift+F5")) cascade();
        if (skin::MenuItem(tr("menu.tile").c_str(), "Shift+F4")) tile();
        if (skin::MenuItem(tr("menu.arrange").c_str())) arrange_icons();
        ImGui::Separator();
        int n = 1;
        for (auto& w : windows) {
            if (!w->open) continue;
            if (skin::MenuItem(fmt("%d %s", n++, w->title().c_str()).c_str())) {
                w->st.minimized = false;
                w->st.focus = true;
            }
        }
        skin::EndMenu();
    }
    if (skin::BeginMenu(tr("menu.help").c_str())) {
        if (skin::MenuItem(tr("menu.help_contents").c_str(), "F1")) open_help("index");
        ImGui::Separator();
        if (skin::MenuItem(tr("menu.about").c_str())) p_->about_open = true;
        skin::EndMenu();
    }
    ImGui::EndMenuBar();
}

// ====================================================================== status bar (C2, C3)
void App::status_bar(float y, float h) {
    ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(vp->Pos.x, y));
    ImGui::SetNextWindowSize(ImVec2(vp->Size.x, h));
    const skin::Palette& p = skin::pal();
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(skin::px(2), skin::px(2)));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, p.face);
    ImGui::Begin("##status", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                                          ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav);
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(2);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    float x = vp->Pos.x + skin::px(2), top = y + skin::px(2), bot = y + h - skin::px(2);
    float s = skin::px(1);
    if (skin::kind() == skin::Kind::Win311) dl->AddRectFilled(ImVec2(vp->Pos.x, y), ImVec2(vp->Pos.x + vp->Size.x, y + s), p.dark);
    auto panel = [&](const std::string& text, float w, ImU32 lamp_col, bool lamp) {
        ImVec2 a(x, top), b(x + w, bot);
        if (skin::kind() == skin::Kind::Win311) skin::Bevel(dl, a, b, true, 1);
        else dl->AddRect(a, b, p.frame, 3.0f);
        float tx = a.x + skin::px(4);
        float ty = std::floor((top + bot - ImGui::GetFontSize()) * 0.5f);
        if (lamp) {
            float d = std::floor(ImGui::GetFontSize() * 0.6f);
            float ly = std::floor((top + bot - d) * 0.5f);
            dl->AddRectFilled(ImVec2(tx, ly), ImVec2(tx + d, ly + d), lamp_col);
            if (skin::kind() == skin::Kind::Win311) {
                dl->AddRect(ImVec2(tx, ly), ImVec2(tx + d, ly + d), p.dark, 0, 0, s);
            }
            tx += d + skin::px(4);
        }
        ImGui::PushClipRect(a, ImVec2(b.x - skin::px(2), b.y), true);
        dl->AddText(ImVec2(tx, ty), p.text, text.c_str());
        ImGui::PopClipRect();
        x = b.x + skin::px(4);
    };
    double reqs = 0;
    for (int i = 0; i < 2; ++i) {
        const BoardSnapshot& b = snap[static_cast<std::size_t>(i)];
        std::string t = fmt("%s: %s  %s  %s", i ? "B" : "A", b.block.empty() ? "-" : b.block.c_str(),
                            b.port.empty() ? link_state_name(b.link).c_str() : b.port.c_str(), b.serial.c_str());
        if (b.link == LinkState::Lost) t += "  " + tr("link.lost");
        ImU32 col = b.connected() ? p.accent_ok : b.link == LinkState::Lost ? p.accent_bad : p.shadow;
        panel(t, skin::px(250), col, true);
        if (b.connected()) reqs += b.req_per_s;
    }
    panel(tr("status.reqs", {std::lround(reqs)}), skin::px(90), 0, false);
    // running job of the active board, with Cancel
    const BoardSnapshot& a = snap[static_cast<std::size_t>(active)];
    std::string busy = a.busy.empty() ? (a.queued ? tr("status.queued", {a.queued}) : tr("status.ready")) : a.busy;
    float right = vp->Pos.x + vp->Size.x - skin::px(2);
    float bw = std::max(skin::px(120), right - x - skin::px(120));
    panel(busy, bw, 0, false);
    if (!a.busy.empty()) {
        ImGui::SetCursorScreenPos(ImVec2(x, top));
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(skin::px(4), 0));
        if (skin::Button(tr("dlg.cancel").c_str(), ImVec2(skin::px(80), bot - top))) board(active_role()).cancel();
        ImGui::PopStyleVar();
        x += skin::px(84);
    }
    std::string lc = afe::current_lang()->code;
    std::transform(lc.begin(), lc.end(), lc.begin(), [](unsigned char ch) { return static_cast<char>(std::toupper(ch)); });
    panel(lc, std::max(skin::px(30), right - x), 0, false);
    ImGui::End();
}

// ====================================================================== operator prompts (C4, [M])
void App::prompts() {
    for (int i = 0; i < 2; ++i) {
        const BoardSnapshot& s = snap[static_cast<std::size_t>(i)];
        const Prompt& pr = s.prompt;
        std::string role = i ? "B" : "A";
        if (pr.kind == Prompt::Kind::None || pr.id == p_->answered[static_cast<std::size_t>(i)]) continue;
        std::string id = tr("msg.board", {role}) + fmt("###prompt%d", i);
        if (!ImGui::IsPopupOpen(id.c_str())) ImGui::OpenPopup(id.c_str());
        skin::DlgIcon icon = pr.kind == Prompt::Kind::Switch ? skin::DlgIcon::Info : skin::DlgIcon::Question;
        if (!skin::BeginDialog(id.c_str(), nullptr, icon)) continue;
        BoardWorker& w = *boards[static_cast<std::size_t>(i)];
        auto done = [&](bool answered) {
            if (answered) p_->answered[static_cast<std::size_t>(i)] = pr.id;
            ImGui::CloseCurrentPopup();
        };
        if (pr.kind == Prompt::Kind::Switch) {
            ImGui::TextUnformatted(tr("prompt.switch_on", {pr.text, role, s.serial}).c_str());
            ImGui::TextUnformatted(tr("prompt.waiting", {s.block.empty() ? std::string("?") : s.block}).c_str());
            if (s.emulator && skin::Button(tr("prompt.flip").c_str(), ImVec2(0, 0), true)) w.emu_switch(afe::regmap::block(pr.block).sw);
            if (s.emulator) ImGui::SameLine();
            if (skin::Button(tr("dlg.cancel").c_str(), ImVec2(skin::px(80), 0))) {
                w.cancel();
                done(true);
            }
        } else if (pr.kind == Prompt::Kind::Measure) {
            ImGui::TextUnformatted(fmt("[M] %s", tx(pr.text).c_str()).c_str());
            if (const afe::Limit* lim = ui::limit_of(pr.key))
                ImGui::TextDisabled("%s", tr("prompt.limit", {tx(lim->desc), lim->window(), lim->src}).c_str());
            ImGui::SetNextItemWidth(skin::px(140));
            char* buf = p_->measure_buf[static_cast<std::size_t>(i)];
            bool enter = ImGui::InputText(pr.unit.c_str(), buf, 32, ImGuiInputTextFlags_CharsScientific | ImGuiInputTextFlags_EnterReturnsTrue);
            if (skin::Button(tr("dlg.ok").c_str(), ImVec2(skin::px(80), 0), true) || enter) {
                char* end = nullptr;
                for (char* q = buf; *q; ++q)
                    if (*q == ',') *q = '.';   // a decimal comma is accepted
                double v = std::strtod(buf, &end);
                w.answer(pr.id, end != buf ? std::optional<double>(v) : std::nullopt, true);
                buf[0] = 0;
                done(true);
            }
            ImGui::SameLine();
            if (skin::Button(tr("dlg.skip").c_str(), ImVec2(skin::px(80), 0))) {
                w.answer(pr.id, std::nullopt, true);
                done(true);
            }
            ImGui::SameLine();
            if (skin::Button(tr("dlg.cancel").c_str(), ImVec2(skin::px(80), 0))) {
                w.answer(pr.id, std::nullopt, false);
                done(true);
            }
        } else {
            ImGui::TextWrapped("%s", tx(pr.text).c_str());
            if (skin::Button(tr("dlg.continue").c_str(), ImVec2(skin::px(90), 0), true)) {
                w.answer(pr.id, std::nullopt, true);
                done(true);
            }
            ImGui::SameLine();
            if (skin::Button(tr("dlg.skip_step").c_str(), ImVec2(skin::px(90), 0))) {
                w.answer(pr.id, std::nullopt, false);
                done(true);
            }
        }
        skin::EndDialog();
    }
}

// ====================================================================== dialogs
void App::dialogs() {
    Pending& p = *p_;
    // ---- messages
    if (!p.msgs.empty()) {
        const auto& m = p.msgs.front();
        std::string id = m.title + "###msg";
        if (!ImGui::IsPopupOpen(id.c_str())) ImGui::OpenPopup(id.c_str());
        if (skin::BeginDialog(id.c_str(), nullptr, m.icon)) {
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + skin::px(380));
            ImGui::TextUnformatted(m.text.c_str());
            ImGui::PopTextWrapPos();
            ImGui::Dummy(ImVec2(0, skin::px(4)));
            if (skin::Button(tr("dlg.ok").c_str(), ImVec2(skin::px(80), 0), true) || ImGui::IsKeyPressed(ImGuiKey_Enter)) {
                ImGui::CloseCurrentPopup();
                p.msgs.erase(p.msgs.begin());
            }
            skin::EndDialog();
        }
        return;
    }
    // ---- function parameters
    if (p.fn_open) {
        const auto* sp = ui::function_spec(p.fn);
        std::string id = tr("dlg.fn_title", {sp->code, ui::function_title(*sp), p.fn_role}) + "###fn";
        if (!ImGui::IsPopupOpen(id.c_str())) ImGui::OpenPopup(id.c_str());
        if (skin::BeginDialog(id.c_str(), nullptr, skin::DlgIcon::Question)) {
            ImGui::TextDisabled("%s", tr("dlg.fn_hint", {sp->fn}).c_str());
            for (std::size_t k = 0; k < sp->params.size(); ++k) {
                const auto& prm = sp->params[k];
                std::string& val = p.fn_vals[k];
                ImGui::PushID(static_cast<int>(k));
                if (prm[1] == "b") {
                    bool b = val == "true";
                    if (skin::Checkbox(prm[0].c_str(), &b)) val = b ? "true" : "false";
                } else {
                    char buf[256];
                    std::snprintf(buf, sizeof buf, "%s", val.c_str());
                    ImGui::SetNextItemWidth(skin::px(200));
                    if (ImGui::InputText(prm[0].c_str(), buf, sizeof buf)) val = buf;
                }
                ImGui::PopID();
            }
            std::string err;
            afe::Json args = afe::Json::object();
            for (std::size_t k = 0; k < sp->params.size(); ++k) {
                const auto& prm = sp->params[k];
                const std::string& val = p.fn_vals[k];
                if (val == prm[2] || val.empty()) continue;
                try {
                    const std::string& kind = prm[1];
                    if (kind == "i") args[prm[0]] = std::stoll(val);
                    else if (kind == "d") args[prm[0]] = std::stod(val);
                    else if (kind == "b") args[prm[0]] = val == "true";
                    else if (kind == "s") args[prm[0]] = val;
                    else if (kind == "json") args[prm[0]] = afe::Json::parse(val);
                    else {   // lists: "1, 2, 3" or "range(a, b[, s])"
                        afe::Json a = afe::Json::array();
                        if (val.rfind("range(", 0) == 0) {
                            std::vector<long long> n;
                            std::string in = val.substr(6);
                            for (std::size_t q = 0; q < in.size();) {
                                std::size_t e = in.find_first_of(",)", q);
                                std::string tok = in.substr(q, e - q);
                                if (tok.find_first_not_of(" ") != std::string::npos) n.push_back(std::stoll(tok));
                                if (e == std::string::npos || in[e] == ')') break;
                                q = e + 1;
                            }
                            long long lo = n.size() > 1 ? n[0] : 0, hi = n.size() > 1 ? n[1] : n.at(0), st = n.size() > 2 ? n[2] : 1;
                            for (long long x = lo; st > 0 ? x < hi : x > hi; x += st) a.push_back(x);
                        } else {
                            std::size_t q = 0;
                            while (q < val.size()) {
                                std::size_t e = val.find(',', q);
                                std::string tok = val.substr(q, e == std::string::npos ? std::string::npos : e - q);
                                tok.erase(0, tok.find_first_not_of(" "));
                                tok.erase(tok.find_last_not_of(" ") + 1);
                                if (!tok.empty()) {
                                    if (kind == "il") a.push_back(std::stoll(tok));
                                    else if (kind == "dl") a.push_back(std::stod(tok));
                                    else a.push_back(tok);
                                }
                                if (e == std::string::npos) break;
                                q = e + 1;
                            }
                        }
                        args[prm[0]] = a;
                    }
                } catch (const std::exception&) {
                    err = tr("dlg.fn_invalid", {prm[0]});
                }
            }
            if (!err.empty()) ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(skin::pal().accent_bad), "%s", err.c_str());
            if (skin::Button(tr("dlg.run").c_str(), ImVec2(skin::px(80), 0), true, err.empty())) {
                run_function(p.fn_role, p.fn, args, sp->code + " " + ui::function_title(*sp));
                p.fn_open = false;
                ImGui::CloseCurrentPopup();
            }
            ImGui::SameLine();
            if (skin::Button(tr("dlg.cancel").c_str(), ImVec2(skin::px(80), 0))) {
                p.fn_open = false;
                ImGui::CloseCurrentPopup();
            }
            skin::EndDialog();
        }
        return;
    }
    // ---- connect (C1, C2, C10, C11)
    if (p.con_open) {
        std::string role = p.con_idx ? "B" : "A";
        std::string id = tr("dlg.connect_title", {role}) + "###con";
        if (!ImGui::IsPopupOpen(id.c_str())) ImGui::OpenPopup(id.c_str());
        if (skin::BeginDialog(id.c_str(), nullptr, skin::DlgIcon::Question)) {
            if (skin::Radio(tr("dlg.con_emulator").c_str(), p.con_kind == 0)) p.con_kind = 0;
            ImGui::SameLine();
            if (skin::Radio(tr("dlg.con_serial").c_str(), p.con_kind == 1)) p.con_kind = 1;
            ImGui::SameLine();
            if (skin::Radio("TCP", p.con_kind == 2)) p.con_kind = 2;
            if (p.con_kind == 1) {
                if (!p.ports.empty() && ImGui::BeginListBox("##ports", ImVec2(skin::px(420), skin::px(90)))) {
                    for (const auto& pi : p.ports) {
                        std::string l = pi.device + "  " + pi.description + (pi.adapter.empty() ? "" : "  [" + pi.adapter + "]");
                        if (skin::Selectable(l.c_str(), pi.device == p.con_port))
                            std::snprintf(p.con_port, sizeof p.con_port, "%s", pi.device.c_str());
                        if (!pi.location.empty() && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", pi.location.c_str());
                    }
                    ImGui::EndListBox();
                } else if (p.ports.empty()) {
                    ImGui::TextDisabled("%s", tr("dlg.con_no_ports").c_str());
                }
                // C7: an FTDI adapter answers small reads only after its latency timer (16 ms default)
                for (const auto& pi : p.ports)
                    if (pi.device == p.con_port && pi.vid == 0x0403)
                        ImGui::TextWrapped("%s", tr("dlg.con_ftdi").c_str());
                ImGui::SetNextItemWidth(skin::px(200));
                ImGui::InputText(tr("dlg.con_port").c_str(), p.con_port, sizeof p.con_port);
                ImGui::TextUnformatted(tr("dlg.con_baud").c_str());
                ImGui::SameLine();
                if (skin::Radio("921600", p.con_baud == 0)) p.con_baud = 0;
                ImGui::SameLine();
                if (skin::Radio(tr("dlg.con_115200").c_str(), p.con_baud == 1)) p.con_baud = 1;
                for (const auto& w : p.map_warn) ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(skin::pal().accent_warn), "%s", w.c_str());
            } else if (p.con_kind == 2) {
                ImGui::SetNextItemWidth(skin::px(200));
                ImGui::InputTextWithHint("host:port", "127.0.0.1:5555", p.con_port, sizeof p.con_port);
            } else {
                ImGui::SetNextItemWidth(skin::px(110));
                ImGui::InputInt(tr("dlg.con_seed").c_str(), &p.con_seed);
                ImGui::SetNextItemWidth(skin::px(110));
                ImGui::InputFloat(tr("dlg.con_ppm").c_str(), &p.con_ppm, 1, 10, "%.1f");
            }
            ImGui::SetNextItemWidth(skin::px(200));
            ImGui::InputText(tr("dlg.con_serial_no").c_str(), p.con_serial, sizeof p.con_serial);
            if (skin::Button(tr("dlg.connect").c_str(), ImVec2(skin::px(90), 0), true)) {
                Connection c;
                c.kind = p.con_kind == 0 ? Connection::Kind::Emulator : p.con_kind == 1 ? Connection::Kind::Serial : Connection::Kind::Tcp;
                c.port = p.con_port;
                c.baud = p.con_baud ? 115200 : 921600;
                c.seed = p.con_seed;
                c.ppm = p.con_ppm;
                settings.serial[static_cast<std::size_t>(p.con_idx)] = p.con_serial;
                boards[static_cast<std::size_t>(p.con_idx)]->set_serial(p.con_serial);
                if (c.kind == Connection::Kind::Serial && !opt.boardmap_path.empty()) {
                    afe::BoardMap m(opt.boardmap_path);
                    std::string loc;
                    for (const auto& pi : p.ports)
                        if (pi.device == c.port) loc = pi.location;
                    m.assign(role, c.port, loc, p.con_serial);
                }
                connect(p.con_idx, c);
                active = p.con_idx;
                p.con_open = false;
                ImGui::CloseCurrentPopup();
            }
            ImGui::SameLine();
            if (skin::Button(tr("dlg.cancel").c_str(), ImVec2(skin::px(90), 0))) {
                p.con_open = false;
                ImGui::CloseCurrentPopup();
            }
            skin::EndDialog();
        }
        return;
    }
    // ---- profiles (C8)
    if (p.prof_open) {
        std::string role = active_role();
        std::string id = tr(p.prof_save ? "dlg.prof_save_title" : "dlg.prof_load_title", {role}) + "###prof";
        if (!ImGui::IsPopupOpen(id.c_str())) ImGui::OpenPopup(id.c_str());
        if (skin::BeginDialog(id.c_str(), nullptr, skin::DlgIcon::Question)) {
            ImGui::SetNextItemWidth(skin::px(380));
            ImGui::InputText(tr("dlg.prof_file").c_str(), p.prof_path, sizeof p.prof_path);
            auto ps = p.prof;
            std::string status;
            afe::Json diff;
            {
                std::lock_guard<std::mutex> lk(ps->m);
                status = ps->status;
                diff = ps->diff;
            }
            std::string path = p.prof_path;
            if (p.prof_save) {
                ImGui::TextUnformatted(tr("dlg.prof_blocks").c_str());
                for (int k = 0; k < 4; ++k) {
                    ImGui::SameLine();
                    skin::Checkbox(afe::emu::AioBoard::ORDER[static_cast<std::size_t>(k)], &p.prof_blocks[k]);
                }
                if (skin::Button(tr("dlg.save").c_str(), ImVec2(skin::px(90), 0), true)) {
                    std::vector<std::string> names;
                    for (int k = 0; k < 4; ++k)
                        if (p.prof_blocks[k]) names.emplace_back(afe::emu::AioBoard::ORDER[static_cast<std::size_t>(k)]);
                    board(role).post(tr("job.save_profile"), [ps, names, path](BoardCtx& c) {
                        afe::save_profile(c.s(), names, path);
                        std::lock_guard<std::mutex> lk(ps->m);
                        ps->status = tr("dlg.prof_saved", {path});
                    });
                }
            } else {
                if (skin::Button(tr("dlg.prof_compare").c_str(), ImVec2(skin::px(90), 0), false)) {
                    board(role).post(tr("job.compare_profile"), [ps, path](BoardCtx& c) {
                        afe::Json prof = afe::load_profile(path);
                        afe::Json d = afe::diff_profile(c.s(), prof);
                        std::lock_guard<std::mutex> lk(ps->m);
                        ps->prof = prof;
                        ps->diff = d;
                        ps->status = tr("dlg.prof_compared");
                    });
                }
                ImGui::SameLine();
                if (skin::Button(tr("dlg.prof_apply").c_str(), ImVec2(0, 0), true)) {
                    board(role).post(tr("job.apply_profile"), [ps, path](BoardCtx& c) {
                        afe::Json prof = afe::load_profile(path);
                        afe::apply_profile(c.s(), prof);
                        afe::Json d = afe::diff_profile(c.s(), prof);
                        std::lock_guard<std::mutex> lk(ps->m);
                        ps->diff = d;
                        ps->status = tr("dlg.prof_applied");
                    });
                }
                if (diff.is_object()) {
                    if (ImGui::BeginTable("##pdiff", 4, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg, ImVec2(skin::px(420), 0))) {
                        for (const char* h : {"dlg.prof_col_block", "dlg.prof_col_reg", "dlg.prof_col_board", "dlg.prof_col_profile"}) ImGui::TableSetupColumn(tr(h).c_str());
                        ImGui::TableHeadersRow();
                        int n = 0;
                        for (const auto& [blk, rows] : diff.as_object())
                            for (std::size_t q = 0; q < rows.size(); ++q, ++n) {
                                ImGui::TableNextRow();
                                ImGui::TableNextColumn();
                                ImGui::TextUnformatted(blk.c_str());
                                for (int c = 0; c < 3; ++c) {
                                    ImGui::TableNextColumn();
                                    const afe::Json& v = rows[q][c];
                                    ImGui::TextUnformatted(v.is_string() ? v.as_string().c_str() : afe::jsonable_text(v).c_str());
                                }
                            }
                        ImGui::EndTable();
                        if (!n) ImGui::TextUnformatted(tr("dlg.prof_no_diff").c_str());
                    }
                }
            }
            if (!status.empty()) ImGui::TextUnformatted(status.c_str());
            if (skin::Button(tr("dlg.close").c_str(), ImVec2(skin::px(90), 0))) {
                p.prof_open = false;
                ImGui::CloseCurrentPopup();
            }
            skin::EndDialog();
        }
        return;
    }
    // ---- path input (no native dialog)
    if (p.path_open) {
        std::string id = p.path_title + "###path";
        if (!ImGui::IsPopupOpen(id.c_str())) ImGui::OpenPopup(id.c_str());
        if (skin::BeginDialog(id.c_str(), nullptr, skin::DlgIcon::Question)) {
            ImGui::SetNextItemWidth(skin::px(420));
            bool enter = ImGui::InputText("##path", p.path_buf, sizeof p.path_buf, ImGuiInputTextFlags_EnterReturnsTrue);
            if (skin::Button(tr("dlg.ok").c_str(), ImVec2(skin::px(80), 0), true) || enter) {
                auto done = p.path_done;
                std::string path = p.path_buf;
                p.path_open = false;
                ImGui::CloseCurrentPopup();
                if (done && !path.empty()) done(path);
            }
            ImGui::SameLine();
            if (skin::Button(tr("dlg.cancel").c_str(), ImVec2(skin::px(80), 0))) {
                p.path_open = false;
                ImGui::CloseCurrentPopup();
            }
            skin::EndDialog();
        }
        return;
    }
    // ---- about
    if (p.about_open) {
        std::string id = tr("dlg.about_title") + "###about";
        if (!ImGui::IsPopupOpen(id.c_str())) ImGui::OpenPopup(id.c_str());
        if (skin::BeginDialog(id.c_str(), nullptr, skin::DlgIcon::Info)) {
            ImGui::PushFont(skin::fonts().bold);
            ImGui::TextUnformatted(tr("app.title").c_str());
            ImGui::PopFont();
            ImGui::TextUnformatted(tr("dlg.about_text").c_str());
            ImGui::TextUnformatted(tr("dlg.about_skin", {settings.skin == skin::Kind::Modern ? tr("menu.skin_modern") : std::string("Windows 3.11"),
                                                         settings.scale * 100, afe::current_lang()->name}).c_str());
            ImGui::Separator();
            // licence lines stay English: they are the licences' own wording
            ImGui::TextUnformatted("Fonts: Noto Sans, Noto Sans Mono - SIL Open Font License 1.1");
            ImGui::TextUnformatted("Dear ImGui, ImPlot - MIT License");
            ImGui::TextUnformatted("FreeType - The FreeType Project License. Portions of this software are");
            ImGui::TextUnformatted("  copyright (c) 2024 The FreeType Project (www.freetype.org). All rights reserved.");
            ImGui::TextUnformatted("stb_image_write - public domain / MIT");
            ImGui::TextUnformatted(tr("dlg.about_icons").c_str());
            ImGui::TextUnformatted(tr("dlg.about_licences").c_str());
            if (skin::Button(tr("dlg.ok").c_str(), ImVec2(skin::px(80), 0), true)) {
                p.about_open = false;
                ImGui::CloseCurrentPopup();
            }
            skin::EndDialog();
        }
    }
}

}  // namespace afeui
