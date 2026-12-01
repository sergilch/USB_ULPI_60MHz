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
    Group(std::string id_, std::string name_key) : Window(std::move(id_), ""), name_(std::move(name_key)) {}
    std::string title() const override { return tr(name_); }
    skin::Icon icon() const override { return skin::Icon::Board; }

protected:
    // lays out icons in rows; returns the index opened (double click / Enter)
    template <class Items>
    int icons(const Items& items) {
        int opened = -1;
        float avail = ImGui::GetContentRegionAvail().x, cell = skin::px(76) + ImGui::GetStyle().ItemSpacing.x;
        int per_row = std::max(1, static_cast<int>(avail / cell));
        int i = 0;
        for (const auto& [key, icon] : items) {
            if (i % per_row) ImGui::SameLine();
            ImGui::PushID(i);
            bool dbl = false;
            skin::IconButton(tr(key).c_str(), icon, &dbl);
            if (dbl || (ImGui::IsItemFocused() && ImGui::IsKeyPressed(ImGuiKey_Enter))) opened = i;
            ImGui::PopID();
            ++i;
        }
        return opened;
    }
    std::string name_;   // key
};

class MainGroup : public Group {
public:
    MainGroup() : Group("group:main", "group.main") {}
    ImVec2 default_size() const override { return ImVec2(skin::px(430), skin::px(210)); }
    void body(App& app) override {
        using I = skin::Icon;
        static const std::pair<const char*, I> items[] = {
            {"icon.tx", I::Tx},           {"icon.rx", I::Rx},     {"icon.pll", I::Pll},
            {"icon.cdr", I::Cdr},         {"icon.console", I::Console}, {"icon.capture", I::Capture},
            {"icon.log", I::Log},         {"icon.dashboard", I::Dashboard}, {"icon.functions", I::Functions},
            {"icon.packet_editor", I::Tx}, {"icon.calibration", I::Results}, {"icon.help", I::Log}};
        std::string r = app.active_role();
        switch (icons(items)) {
        case 0: app.open_block(r, "TX"); break;
        case 1: app.open_block(r, "RX"); break;
        case 2: app.open_block(r, "PLL"); break;
        case 3: app.open_block(r, "CDR"); break;
        case 4: app.open_console(r); break;
        case 5: {
            App* ap = &app;
            app.ask_path(tr("dlg.open_capture"), app.capture_dir() + "/", [ap, r](const std::string& path) {
                try {
                    auto [words, meta] = afe::rxdecode::load(path);
                    afe::Json m = afe::Json::object();
                    for (const auto& [k, v] : meta) m[k] = v;
                    ap->open_capture(r, words, m, path);
                } catch (const std::exception& e) {
                    ap->message(tr("dlg.open_capture"), e.what(), skin::DlgIcon::Warn);
                }
            });
            break;
        }
        case 6: app.open_log(r); break;
        case 7: app.open_dashboard(); break;
        case 8: app.open_functions(r); break;
        case 9: app.open_packet_editor(r); break;
        case 10: app.open_calibration(r); break;
        case 11: app.open_help("index"); break;
        default: break;
        }
    }
};

class ProcGroup : public Group {
public:
    ProcGroup() : Group("group:procedures", "group.procedures") {}
    ImVec2 default_size() const override { return ImVec2(skin::px(430), skin::px(210)); }
    void body(App& app) override {
        using I = skin::Icon;
        static const std::pair<const char*, I> items[] = {
            {"icon.tx_bringup", I::Procedure},  {"icon.rx_bringup", I::Procedure}, {"icon.pll_bringup", I::Procedure},
            {"icon.cdr_bringup", I::Procedure}, {"icon.board_wizard", I::Procedure}, {"icon.loopback", I::Cable},
            {"icon.squelch_matrix", I::Functions}, {"icon.tx_rx_cdr", I::Cdr}, {"icon.pll_cdr", I::Pll}};
        static const char* procs[] = {"tx_bringup", "rx_bringup", "pll_bringup", "cdr_bringup", "board_bringup"};
        static const char* fns[] = {"loopback", "squelch_matrix", "tx_rx_cdr", "pll_cdr"};
        std::string r = app.active_role();
        int k = icons(items);
        if (k < 0) return;
        if (!app.snapshot(r).connected()) {
            app.message(tr("group.procedures"), tr("msg.not_connected", {r}), skin::DlgIcon::Warn);
            return;
        }
        if (k < 5) app.open_runner(r, procs[k]);
        else app.ask_function(r, fns[k - 5]);
    }
};

// ====================================================================== all functions
class Functions : public Window {
public:
    explicit Functions(const std::string& rl) : Window(rl + ":functions", rl) {}
    std::string title() const override { return tr("win.functions", {role}); }
    skin::Icon icon() const override { return skin::Icon::Functions; }
    ImVec2 default_size() const override { return ImVec2(skin::px(520), skin::px(480)); }
    void body(App& app) override {
        bool con = app.snapshot(role).connected();
        for (const char* blk : {"TX", "RX", "PLL", "CDR", ""}) {
            ImGui::SeparatorText(*blk ? tr("fns.block", {blk}).c_str() : tr("fns.cross").c_str());
            std::vector<std::string> fns;
            for (const auto& s : function_specs())
                if (s.block == blk) fns.push_back(s.fn);
            function_buttons(app, role, fns);
        }
        ImGui::SeparatorText(tr("fns.procedures").c_str());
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
            if (skin::Button(p.c_str(), ImVec2(0, 0), false, con)) app.open_runner(role, p);
        }
    }

private:
    std::vector<std::string> procs_;
};

}  // namespace

std::unique_ptr<Window> make_group_main() { return std::make_unique<MainGroup>(); }
std::unique_ptr<Window> make_group_procedures() { return std::make_unique<ProcGroup>(); }
std::unique_ptr<Window> make_functions(const std::string& role) { return std::make_unique<Functions>(role); }

}  // namespace afeui::ui
