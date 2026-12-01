// groups.cpp - the "program groups" of the main window (6.2): icons that open the block
// windows, the console, log, dashboard, capture viewer and the procedures.  An icon opens
// on a double click or Enter, as in Program Manager; the active board is chosen in the
// Board menu.
#include "afe/procedure.hpp"
#include "afe/rxdecode.hpp"
#include "ui/windows.hpp"

namespace afeui::ui {

namespace {

class Group : public Window {
public:
    Group(std::string id_, std::string name) : Window(std::move(id_), ""), name_(std::move(name)) {}
    std::string title() const override { return name_; }
    skin::Icon icon() const override { return skin::Icon::Board; }

protected:
    // lays out icons in rows; returns the index opened (double click / Enter)
    template <class Items>
    int icons(const Items& items) {
        int opened = -1;
        float avail = ImGui::GetContentRegionAvail().x, cell = skin::px(76) + ImGui::GetStyle().ItemSpacing.x;
        int per_row = std::max(1, static_cast<int>(avail / cell));
        int i = 0;
        for (const auto& [label, icon] : items) {
            if (i % per_row) ImGui::SameLine();
            ImGui::PushID(i);
            bool dbl = false;
            skin::IconButton(label, icon, &dbl);
            if (dbl || (ImGui::IsItemFocused() && ImGui::IsKeyPressed(ImGuiKey_Enter))) opened = i;
            ImGui::PopID();
            ++i;
        }
        return opened;
    }
    std::string name_;
};

class MainGroup : public Group {
public:
    MainGroup() : Group("group:main", "Main") {}
    ImVec2 default_size() const override { return ImVec2(skin::px(430), skin::px(210)); }
    void body(App& app) override {
        using I = skin::Icon;
        static const std::pair<const char*, I> items[] = {
            {"TX", I::Tx},          {"RX", I::Rx},       {"PLL", I::Pll},           {"CDR", I::Cdr},     {"Console", I::Console},
            {"Capture", I::Capture}, {"Log", I::Log},    {"Dashboard", I::Dashboard}, {"Functions", I::Functions},
            {"Packet editor", I::Tx}};
        std::string r = app.active_role();
        switch (icons(items)) {
        case 0: app.open_block(r, "TX"); break;
        case 1: app.open_block(r, "RX"); break;
        case 2: app.open_block(r, "PLL"); break;
        case 3: app.open_block(r, "CDR"); break;
        case 4: app.open_console(r); break;
        case 5: {
            App* ap = &app;
            app.ask_path("Open capture", app.capture_dir() + "/", [ap, r](const std::string& path) {
                try {
                    auto [words, meta] = afe::rxdecode::load(path);
                    afe::Json m = afe::Json::object();
                    for (const auto& [k, v] : meta) m[k] = v;
                    ap->open_capture(r, words, m, path);
                } catch (const std::exception& e) {
                    ap->message("Open capture", e.what(), skin::DlgIcon::Warn);
                }
            });
            break;
        }
        case 6: app.open_log(r); break;
        case 7: app.open_dashboard(); break;
        case 8: app.open_functions(r); break;
        case 9: app.open_packet_editor(r); break;
        default: break;
        }
    }
};

class ProcGroup : public Group {
public:
    ProcGroup() : Group("group:procedures", "Procedures") {}
    ImVec2 default_size() const override { return ImVec2(skin::px(430), skin::px(210)); }
    void body(App& app) override {
        using I = skin::Icon;
        static const std::pair<const char*, I> items[] = {
            {"TX bring-up", I::Procedure},  {"RX bring-up", I::Procedure}, {"PLL bring-up", I::Procedure},
            {"CDR bring-up", I::Procedure}, {"Board wizard", I::Procedure}, {"Loopback", I::Cable},
            {"Squelch matrix", I::Functions}, {"TX>RX>CDR", I::Cdr}, {"PLL>CDR", I::Pll}};
        static const char* procs[] = {"tx_bringup", "rx_bringup", "pll_bringup", "cdr_bringup", "board_bringup"};
        static const char* fns[] = {"loopback", "squelch_matrix", "tx_rx_cdr", "pll_cdr"};
        std::string r = app.active_role();
        int k = icons(items);
        if (k < 0) return;
        if (!app.snapshot(r).connected()) {
            app.message("Procedures", "Board " + r + " is not connected (File > Connect).", skin::DlgIcon::Warn);
            return;
        }
        if (k < 5) app.run_procedure(r, procs[k]);
        else app.ask_function(r, fns[k - 5]);
    }
};

// ====================================================================== all functions
class Functions : public Window {
public:
    explicit Functions(const std::string& rl) : Window(rl + ":functions", rl) {}
    std::string title() const override { return role + ": Functions"; }
    skin::Icon icon() const override { return skin::Icon::Functions; }
    ImVec2 default_size() const override { return ImVec2(skin::px(520), skin::px(480)); }
    void body(App& app) override {
        bool con = app.snapshot(role).connected();
        for (const char* blk : {"TX", "RX", "PLL", "CDR", ""}) {
            ImGui::SeparatorText(*blk ? (std::string(blk) + " block").c_str() : "Cross-block (3.7)");
            std::vector<std::string> fns;
            for (const auto& s : function_specs())
                if (s.block == blk) fns.push_back(s.fn);
            function_buttons(app, role, fns);
        }
        ImGui::SeparatorText("Procedures (step lists, T9 X11 P10 D11 X-5)");
        if (procs_.empty()) {
            try {
                procs_ = afe::available_procedures();
            } catch (const std::exception& e) {
                procs_ = {};
                ImGui::TextUnformatted(e.what());
            }
        }
        bool first = true;
        for (const auto& p : procs_) {
            if (!first) ImGui::SameLine();
            first = false;
            if (skin::Button(p.c_str(), ImVec2(0, 0), false, con)) app.run_procedure(role, p);
        }
        ImGui::TextDisabled("The procedure runner with step view, resume and reports is S6.");
    }

private:
    std::vector<std::string> procs_;
};

}  // namespace

std::unique_ptr<Window> make_group_main() { return std::make_unique<MainGroup>(); }
std::unique_ptr<Window> make_group_procedures() { return std::make_unique<ProcGroup>(); }
std::unique_ptr<Window> make_functions(const std::string& role) { return std::make_unique<Functions>(role); }

}  // namespace afeui::ui
