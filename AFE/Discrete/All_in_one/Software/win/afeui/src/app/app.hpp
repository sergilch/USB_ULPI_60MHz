// app.hpp - the application (SOFTWARE_PLAN.md 6.3): main window like Program Manager with
// a menu bar, MDI child windows and a status bar, over two board workers (roles A, B).
//
// The platform layer (main_win32.cpp: Win32 + Direct3D 11; main_shots.cpp: headless) owns
// the ImGui context and the renderer and calls frame() once per frame between NewFrame()
// and Render().  The App never touches a board directly: every action is a job posted to
// the board's worker, every view draws from the snapshot taken at the start of the frame.
#pragma once
#include <array>
#include <functional>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "app/board.hpp"
#include "imgui.h"
#include "imgui_internal.h"
#include "implot.h"
#include "skin/skin.hpp"

namespace afeui {

class App;

// an MDI child window
class Window {
public:
    Window(std::string id_, std::string role_) : id(std::move(id_)), role(std::move(role_)) {}
    virtual ~Window() = default;
    virtual std::string title() const = 0;
    virtual ImVec2 default_size() const { return ImVec2(520, 420); }
    virtual skin::Icon icon() const { return skin::Icon::Board; }
    virtual void body(App& app) = 0;
    virtual ImGuiWindowFlags flags() const { return 0; }
    const std::string id;     // unique: "A:TX", "result:7", ...
    const std::string role;   // board ("" none)
    bool open = true;
    skin::MdiState st;
    ImVec2 default_pos{0, 0};
};

struct Settings {
    skin::Kind skin = skin::Kind::Win311;
    int scale = 1;
    double poll_s = 0.2;
    bool verify = true;
    bool auto_switch = true;     // emulated boards: flip the switches for the operator
    bool emu_answers = true;     // emulated boards: answer [M] readings from the model
    std::array<Connection, 2> conn;
    std::array<std::string, 2> serial{"AIO-A", "AIO-B"};
    std::string lang = "en";
    bool debug_log = false;      // Options > Record user actions (debug)
};

class App {
public:
    struct Options {
        std::string font_dir;        // shared/fonts
        std::string outdir;          // results
        std::string settings_path;   // "" = not stored
        std::string boardmap_path;   // C11 ("" = not stored)
        bool threaded = true;        // false: pump the workers in frame() (headless)
        bool caption = false;        // draw the application caption (headless shots)
        std::string log_dir;         // debug action logs ("" = none: tests, shots)
        bool debug = false;          // --debug / Debug build: record the actions from the start
    };
    explicit App(Options opt);
    ~App();

    void frame();
    // after ImGui::Render() (and drawing it): applies a requested skin change
    void end_frame();
    // the skin was (re)applied and the font atlas rebuilt: the renderer uploads it again
    bool take_font_changed();
    bool quit = false;

    // ---- boards
    std::array<std::unique_ptr<BoardWorker>, 2> boards;
    std::array<BoardSnapshot, 2> snap;   // taken at the start of the frame
    int active = 0;                      // board for new windows
    static int index(const std::string& role) { return role == "B" ? 1 : 0; }
    BoardWorker& board(const std::string& role) { return *boards[static_cast<std::size_t>(index(role))]; }
    const BoardSnapshot& snapshot(const std::string& role) const { return snap[static_cast<std::size_t>(index(role))]; }
    std::string active_role() const { return active ? "B" : "A"; }
    void connect(int idx, const Connection& c);
    // post a job that produces a result (opened in a result window)
    void run_function(const std::string& role, const std::string& fn, const afe::Json& args, const std::string& label);
    void run_procedure(const std::string& role, const std::string& pid);

    // ---- windows
    std::vector<std::unique_ptr<Window>> windows;
    Window* find(const std::string& id);
    Window* show(std::unique_ptr<Window> w);   // an existing window with the id is brought to the front
    void open_block(const std::string& role, const std::string& block);
    void open_console(const std::string& role);
    void open_log(const std::string& role);
    void open_dashboard();
    void open_functions(const std::string& role);
    void open_packet_editor(const std::string& role);
    void open_capture(const std::string& role, const std::vector<std::uint32_t>& words, const afe::Json& meta,
                      const std::string& name);
    void open_result(const std::string& role, const afe::ResultPtr& r);
    void open_main_groups();
    void activate_last();   // the window used last, after another one was closed / minimised
    void open_help(const std::string& page);   // help viewer (shared/lang/<code>/help/<page>.md)
    void open_runner(const std::string& role, const std::string& pid);   // procedure runner (Q1)
    void open_calibration(const std::string& role);                      // calibration DB (Q4)
    void cascade();
    void tile();
    void arrange_icons();

    // ---- dialogs (modal, one at a time per kind)
    void message(const std::string& title, const std::string& text, skin::DlgIcon icon = skin::DlgIcon::Info);
    void ask_function(const std::string& role, const std::string& fn);   // parameter form
    void ask_connect(int idx);
    void ask_profile(bool save);
    // save: a save dialog (a file may be created / overwritten), else an open dialog
    void ask_path(const std::string& title, const std::string& initial, std::function<void(const std::string&)> done, bool save = false);

    // ---- settings
    Settings settings;
    void apply_skin(skin::Kind k, int scale);   // outside NewFrame()..Render() only
    // from the UI: the skin changes in end_frame() (the font atlas is locked during a frame)
    void request_skin(skin::Kind k, int scale);
    // language (shared/lang/<code>.json, "qps" = pseudo); applied in end_frame()
    void request_lang(const std::string& code);
    void apply_lang(const std::string& code);
    void load_settings();
    void save_settings() const;
    Options opt;
    ImRect workspace;
    int result_seq = 0;
    std::string capture_dir() const;
    // platform hook: native open / save dialog (no hook: ask_path shows its own; "" = cancelled)
    std::function<std::string(bool save, const std::string& title, const std::string& initial)> file_dialog;
    // platform hook: open a document (an HTML report) with the system's program; none: a message
    std::function<void(const std::string& path)> open_document;
    void show_document(const std::string& title, const std::string& path);
    // time shown in the UI: the active board's clock (virtual for the emulator)
    double now() const;

private:
    void menu_bar();
    void status_bar(float y, float h);
    void caption_bar(float h);
    void dialogs();
    void take_results();
    void prompts();
    bool font_changed_ = false;
    bool skin_pending_ = false;
    skin::Kind skin_req_ = skin::Kind::Win311;
    int scale_req_ = 1;
    std::string lang_req_;
    std::set<std::string> lang_logged_;   // texts without translation already in the log
    void log_lang_gaps();
    void set_action_log(bool on);   // starts / stops the debug action log (actionlog.hpp)
    struct Pending;
    std::unique_ptr<Pending> p_;
};

// ---------------------------------------------------------------- shared helpers (ui/common.cpp)
namespace ui {
std::string fmt(const char* f, ...);    // display text: floats with the UI language's decimal separator
std::string cfmt(const char* f, ...);   // invariant (files, IDs)
std::string hex(std::uint32_t v, int digits);
// a register field shown and edited through the board worker (writes are jobs)
class BlockView {
public:
    BlockView(App& app, const std::string& role, const std::string& block);
    App& app;
    const std::string role, block;
    const BoardSnapshot& s;
    const afe::regmap::Block& rb;
    bool live() const { return s.live(block); }
    bool known(const std::string& reg) const { return s.reg(block, reg).has_value(); }
    std::uint32_t reg(const std::string& reg) const { return s.reg(block, reg).value_or(0); }
    std::uint32_t field(const std::string& reg, const std::string& f) const;
    void write_field(const std::string& reg, const std::string& f, std::int64_t v);
    void write_field(const std::string& reg, const std::string& f, const std::string& enum_name);
    void write_reg(const std::string& reg, std::uint32_t v);
    void job(const std::string& what, BoardWorker::Job j);
    // C5: banner when the block is not selected; begins a disabled scope when not live
    void banner();
    void end();
    // widgets bound to fields
    bool check(const char* label, const std::string& reg, const std::string& f);
    void checks(const std::string& reg, const std::vector<std::string>& except = {});   // every 1-bit RW field
    bool combo(const char* label, const std::string& reg, const std::string& f, float width = 0);
    bool radios(const std::string& reg, const std::string& f, const std::vector<std::pair<std::string, std::string>>& items = {});
    bool input(const char* label, const std::string& reg, const std::string& f, int lo, int hi, float width = 0, int step = 1);
    bool input_reg(const char* label, const std::string& reg, int lo, int hi, float width = 0, int step = 1);
    void pulse(const char* label, const std::string& reg, const std::string& f);
    void lamp(const char* label, const std::string& reg, const std::string& f, ImU32 on_col = 0, bool invert = false);
    void value(const char* label, const std::string& text);

private:
    bool disabled_ = false;
};
// a number field committed with Enter, plus - / + buttons that commit at once (an edit
// left without Enter is dropped); width: the whole widget without the label
bool input_int(const char* label, int* v, int step = 1, float width = 0);
// forget the rates and histories (a new App)
void reset_state();
// a rate from successive counter values (16-bit wrap etc.), per key, on the board clock
double rate(const std::string& key, std::uint32_t value, double t, std::uint32_t mask);
void history(const std::string& key, double t, double v, std::size_t max = 600);
const std::vector<std::pair<double, double>>* history_of(const std::string& key);
void function_buttons(App& app, const std::string& role, const std::vector<std::string>& fns);
// [label, fn] of section 3 per block
struct FunctionSpec {
    std::string code, fn, block, title;
    std::vector<std::array<std::string, 3>> params;   // key, kind (i d b s il dl sl json), default text
};
const std::vector<FunctionSpec>& function_specs();
const FunctionSpec* function_spec(const std::string& fn);
std::string function_title(const FunctionSpec& s);   // tr("fn.<fn>")
std::string verdict_label(const std::string& v);     // pass / fail / ... in the UI language ("" no verdict)
const afe::Limit* limit_of(const std::string& id);   // shared limits; nullptr: no such limit
// plot item style of the skin: line weight = scale, optional colour (0 = automatic) and markers
ImPlotSpec plot_spec(ImU32 col = 0, bool markers = false);
// a line diagram of the TX terminations (T5)
void line_diagram(bool dp_pu, bool hs_term, bool pd0, bool pd1, float w, float h);
}  // namespace ui

}  // namespace afeui
