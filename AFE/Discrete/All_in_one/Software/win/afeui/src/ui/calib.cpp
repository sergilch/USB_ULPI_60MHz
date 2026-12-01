// calib.cpp - calibration database of a board (Q4, S6): the values the functions stored
// (squelch / disconnect scale, codes, TAP_S, PLL VTUNE at 480 MHz, CDR V_A, IDELAY centre,
// TX amplitude per code) with their source and time, edited by the operator (source
// "operator"), removed, and the history.  "Apply calibrated defaults" writes the stored
// codes into the blocks (afe::apply_calibration); the conversions (RX trip in mV, the
// drivers' ratios) read the DB directly.  The DB is <outdir>/calib/<serial>.json.

#include "afe/functions.hpp"
#include "ui/windows.hpp"

namespace afeui::ui {

namespace {

struct CalState {
    std::mutex m;
    afe::Json entries = afe::Json::object(), history = afe::Json::array();
    std::string path, status;
    bool loaded = false;
};

// tr-keys: cal.k.tx_amp cal.k.sq_ratio cal.k.dc_ratio cal.k.v_sq cal.k.v_disc cal.k.tap_s cal.k.v480 cal.k.va cal.k.idly
const std::pair<const char*, const char*> KNOWN[] = {
    {"tx.amp_mV_per_code", "cal.k.tx_amp"}, {"rx.sq_ratio", "cal.k.sq_ratio"},  {"rx.dc_ratio", "cal.k.dc_ratio"},
    {"rx.v_sq_code", "cal.k.v_sq"},         {"rx.v_disc_code", "cal.k.v_disc"}, {"rx.tap_s", "cal.k.tap_s"},
    {"pll.v480_V", "cal.k.v480"},           {"cdr.va_480_mV", "cal.k.va"},      {"cdr.idly_centre", "cal.k.idly"},
};

std::string describe(const std::string& key) {
    for (const auto& [k, t] : KNOWN)
        if (key == k) return tr(t);
    return "";
}

std::string value_text(const afe::Json& v) {
    if (v.is_null()) return "-";
    if (v.is_number() && !v.is_int()) return afe::current_lang()->fmt_g(v.as_double(), 6);
    return afe::jsonable_text(v);
}

// "1,5" / "1.5" / "12" / anything else as a string
afe::Json parse_value(std::string t) {
    for (auto& ch : t)
        if (ch == ',') ch = '.';
    char* end = nullptr;
    long long i = std::strtoll(t.c_str(), &end, 10);
    if (end && *end == 0 && !t.empty()) return afe::Json(i);
    double d = std::strtod(t.c_str(), &end);
    if (end && *end == 0 && !t.empty()) return afe::Json(d);
    return afe::Json(t);
}

class CalibWindow : public Window {
public:
    explicit CalibWindow(const std::string& rl) : Window(rl + ":calib", rl), st_(std::make_shared<CalState>()) {}
    std::string title() const override { return tr("win.calib", {role}); }
    skin::Icon icon() const override { return skin::Icon::Results; }
    ImVec2 default_size() const override { return ImVec2(skin::px(640), skin::px(440)); }

    void body(App& app) override {
        const BoardSnapshot& s = app.snapshot(role);
        bool con = s.connected();
        afe::Json entries, history;
        std::string path, status;
        bool loaded = false;
        {
            std::lock_guard<std::mutex> lk(st_->m);
            entries = st_->entries;
            history = st_->history;
            path = st_->path;
            status = st_->status;
            loaded = st_->loaded;
        }
        if (con && (!loaded || s.serial != serial_)) {
            serial_ = s.serial;
            refresh(app);
        }
        if (!con) {
            ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(skin::pal().accent_bad), "%s", tr("blk.not_connected").c_str());
            return;
        }
        ImGui::TextUnformatted(tr("cal.head", {s.serial}).c_str());
        ImGui::TextDisabled("%s", path.empty() ? tr("cal.in_memory").c_str() : path.c_str());
        if (skin::Button(tr("cal.apply").c_str(), ImVec2(0, 0), true, s.busy.empty())) {
            auto cs = st_;
            app.board(role).post(tr("job.apply_cal"), [cs](BoardCtx& c) {
                c.result(afe::apply_calibration(c.s()));
            });
        }
        ImGui::SameLine();
        if (skin::Button(tr("cal.refresh").c_str())) refresh(app);
        ImGui::SameLine();
        ImGui::TextDisabled("%s", status.c_str());

        // ---- values
        if (ImGui::BeginTable("##cal", 5, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders | ImGuiTableFlags_SizingStretchProp)) {
            ImGui::TableSetupColumn(tr("cal.col_key").c_str());
            ImGui::TableSetupColumn(tr("col.value").c_str());
            ImGui::TableSetupColumn(tr("res.col_source").c_str());
            ImGui::TableSetupColumn(tr("cal.col_time").c_str());
            ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed);   // fits its buttons
            ImGui::TableHeadersRow();
            int i = 0;
            for (const auto& [k, e] : entries.as_object()) {
                ImGui::PushID(i++);
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(k.c_str());
                if (std::string d = describe(k); !d.empty() && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", d.c_str());
                ImGui::TableNextColumn();
                if (edit_ == k) {
                    ImGui::SetNextItemWidth(-1);
                    if (ImGui::InputText("##v", buf_, sizeof buf_, ImGuiInputTextFlags_EnterReturnsTrue)) commit(app, k, buf_);
                } else {
                    ImGui::TextUnformatted(value_text(e["value"]).c_str());
                }
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(e.get_string("src", "").c_str());
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(e.get_string("t", "").c_str());
                ImGui::TableNextColumn();
                if (edit_ == k) {
                    if (skin::Button(tr("dlg.ok").c_str())) commit(app, k, buf_);
                    ImGui::SameLine();
                    if (skin::Button(tr("dlg.cancel").c_str())) edit_.clear();
                } else {
                    if (skin::Button(tr("cal.edit").c_str())) {
                        edit_ = k;
                        std::snprintf(buf_, sizeof buf_, "%s", value_text(e["value"]).c_str());
                    }
                    ImGui::SameLine();
                    if (skin::Button("x")) remove(app, k);
                }
                ImGui::PopID();
            }
            ImGui::EndTable();
        }
        if (entries.size() == 0) ImGui::TextDisabled("%s", tr("cal.empty").c_str());
        // ---- a new value
        ImGui::SetNextItemWidth(skin::px(160));
        ImGui::InputTextWithHint("##nk", tr("cal.col_key").c_str(), new_key_, sizeof new_key_);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(skin::px(100));
        ImGui::InputTextWithHint("##nv", tr("col.value").c_str(), new_val_, sizeof new_val_);
        ImGui::SameLine();
        if (skin::Button(tr("cal.add").c_str(), ImVec2(0, 0), false, *new_key_ && *new_val_)) {
            commit(app, new_key_, new_val_);
            new_key_[0] = new_val_[0] = 0;
        }
        // ---- history
        // unframed: a framed header has the selection colour in the 3.11 skin
        if (ImGui::TreeNodeEx("##hist_node", ImGuiTreeNodeFlags_NoTreePushOnOpen, "%s",
                              tr_n("cal.history", static_cast<double>(history.size()), {history.size()}).c_str())) {
            if (ImGui::BeginTable("##hist", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH)) {
                for (std::size_t q = history.size(); q-- > 0;) {
                    const afe::Json& h = history[q];
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                    ImGui::TextUnformatted(h.get_string("t", "").c_str());
                    ImGui::TableNextColumn();
                    ImGui::TextUnformatted(h.get_string("key", "").c_str());
                    ImGui::TableNextColumn();
                    ImGui::TextUnformatted(h["value"].is_null() ? tr("cal.removed").c_str() : value_text(h["value"]).c_str());
                    ImGui::TableNextColumn();
                    ImGui::TextUnformatted(h.get_string("src", "").c_str());
                }
                ImGui::EndTable();
            }
        }
    }

private:
    std::shared_ptr<CalState> st_;
    std::string serial_, edit_;
    char buf_[64] = "", new_key_[64] = "", new_val_[64] = "";

    static void read(const std::shared_ptr<CalState>& cs, BoardCtx& c) {
        std::lock_guard<std::mutex> lk(cs->m);
        cs->entries = c.s().cal.entries();
        cs->history = c.s().cal.history();
        cs->path = c.s().cal.path;
        cs->loaded = true;
    }
    void refresh(App& app) {
        auto cs = st_;
        {
            std::lock_guard<std::mutex> lk(cs->m);
            cs->loaded = true;   // asked: not again every frame
        }
        app.board(role).post(tr("job.read_cal"), [cs](BoardCtx& c) { read(cs, c); }, false);
    }
    void commit(App& app, const std::string& key, const std::string& text) {
        edit_.clear();
        auto cs = st_;
        afe::Json v = parse_value(text);
        app.board(role).post(tr("job.set_cal", {key}), [cs, key, v](BoardCtx& c) {
            c.s().cal.set(key, v, "operator");
            if (key == "rx.sq_ratio" || key == "rx.dc_ratio")   // the driver's conversion follows
                if (v.is_number()) c.s().rx().calib()[key.substr(3)] = v;
            read(cs, c);
            c.publish();
            std::lock_guard<std::mutex> lk(cs->m);
            cs->status = tr("cal.set_done", {key});
        });
    }
    void remove(App& app, const std::string& key) {
        auto cs = st_;
        app.board(role).post(tr("job.remove_cal", {key}), [cs, key](BoardCtx& c) {
            c.s().cal.remove(key, "operator");
            read(cs, c);
            c.publish();
        });
    }
};

}  // namespace

std::unique_ptr<Window> make_calibration(const std::string& role) { return std::make_unique<CalibWindow>(role); }

}  // namespace afeui::ui
