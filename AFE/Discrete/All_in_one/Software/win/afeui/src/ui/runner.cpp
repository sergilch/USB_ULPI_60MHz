// runner.cpp - procedure runner (Q1, S6): the step list of a procedure with each step's
// status, the selected step's instruction text (translated), its manual readings with
// units and limits, verdicts, notes and results, and an operator note.  Steps run one per
// board job through ProcedureRunner::step, so a run can be paused between steps
// (Pause), resumed (Run remaining), a step repeated or skipped, and Cancel in the status
// bar stops the running step.  The run is saved after every step (<outdir>/runs, the
// format of the Python prototype); Open run... continues a saved run, Report writes the
// HTML report (afe/report.hpp) in the UI language.
// Manual readings [M] are asked by the operator prompt of the board (App::prompts), which
// shows the limit of the reading.
#include <filesystem>

#include "afe/procedure.hpp"
#include "afe/report.hpp"
#include "ui/windows.hpp"

namespace afeui::ui {

ImU32 verdict_color(const std::string& v) {
    const skin::Palette& p = skin::pal();
    if (v == afe::PASS) return p.accent_ok;
    if (v == afe::FAIL) return p.accent_bad;
    if (v == afe::MARGINAL) return p.accent_warn;
    return p.text_disabled;
}

namespace {

namespace fs = std::filesystem;

// shared by the window and its jobs
struct RunState {
    std::mutex m;
    afe::Json proc;                        // the procedure (includes expanded)
    afe::Json steps = afe::Json::object(); // sid -> entry (Run::steps)
    std::string path, board, t_start;      // the saved run
    std::string current;                   // step running ("" none)
    bool running = false, pause = false;
    std::string status;
};

bool done_ok(const std::string& cs) { return cs == afe::PASS || cs == afe::INFO || cs == afe::MARGINAL; }

class RunnerWindow : public Window {
public:
    RunnerWindow(const std::string& rl, const std::string& pid) : Window(rl + ":run:" + pid, rl), pid_(pid), st_(std::make_shared<RunState>()) {
        try {
            st_->proc = afe::load_procedure(pid);
        } catch (const std::exception& e) {
            error_ = e.what();
        }
    }
    std::string title() const override {
        std::string t = st_->proc.is_object() ? tx(st_->proc.get_string("title", pid_)) : pid_;
        return tr("win.runner", {role, t});
    }
    skin::Icon icon() const override { return skin::Icon::Procedure; }
    ImVec2 default_size() const override { return ImVec2(skin::px(760), skin::px(540)); }

    void body(App& app) override {
        if (!error_.empty()) {
            ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(skin::pal().accent_bad), "%s", error_.c_str());
            return;
        }
        // a copy of the state for this frame
        afe::Json steps;
        std::string current, path, status;
        bool running = false;
        {
            std::lock_guard<std::mutex> lk(st_->m);
            steps = st_->steps;
            current = st_->current;
            running = st_->running;
            path = st_->path;
            status = st_->status;
        }
        const auto& defs = st_->proc["steps"].as_array();
        if (sel_ < 0 && !defs.empty()) sel_ = 0;
        const BoardSnapshot& s = app.snapshot(role);
        bool con = s.connected();

        // ---- header: verdict, counts, file
        std::string worst;
        int nrun = 0;
        for (const auto& d : defs)
            if (const afe::Json* e = steps.find(d["id"].as_string())) {
                ++nrun;
                std::string v = e->get_string("status", "");
                if (afe::verdict_order(v) > afe::verdict_order(worst)) worst = v;
            }
        skin::Lamp("", nrun > 0, verdict_color(worst), nrun > 0);
        ImGui::SameLine(0, skin::px(6));
        ImGui::PushFont(skin::fonts().bold);
        ImGui::TextUnformatted((tr("run.head", {nrun, defs.size()}) + (nrun ? "  " + verdict_label(worst) : std::string())).c_str());
        ImGui::PopFont();
        ImGui::SameLine();
        ImGui::TextDisabled("%s", (s.serial + (path.empty() ? "" : "  " + fs::path(path).filename().string())).c_str());

        // ---- buttons
        bool idle = !running && con;
        if (skin::Button(tr("run.remaining").c_str(), ImVec2(0, 0), true, idle)) {
            std::vector<std::string> ids;
            for (const auto& d : defs) {
                const afe::Json* e = steps.find(d["id"].as_string());
                if (!e || !done_ok(e->get_string("status", ""))) ids.push_back(d["id"].as_string());
            }
            start(app, ids);
        }
        ImGui::SameLine();
        if (skin::Button(tr("run.from_selected").c_str(), ImVec2(0, 0), false, idle && sel_ >= 0)) {
            std::vector<std::string> ids;
            for (std::size_t i = static_cast<std::size_t>(sel_); i < defs.size(); ++i) ids.push_back(defs[i]["id"].as_string());
            start(app, ids);
        }
        ImGui::SameLine();
        if (skin::Button(tr("run.repeat").c_str(), ImVec2(0, 0), false, idle && sel_ >= 0))
            start(app, {defs[static_cast<std::size_t>(sel_)]["id"].as_string()});
        ImGui::SameLine();
        if (skin::Button(tr("run.skip").c_str(), ImVec2(0, 0), false, !running && sel_ >= 0)) skip(defs[static_cast<std::size_t>(sel_)]);
        ImGui::SameLine();
        if (skin::Button(tr("run.pause").c_str(), ImVec2(0, 0), false, running)) {
            std::lock_guard<std::mutex> lk(st_->m);
            st_->pause = true;
            st_->status = tr("run.pausing");
        }
        if (skin::Button(tr("run.new").c_str(), ImVec2(0, 0), false, !running)) {
            std::lock_guard<std::mutex> lk(st_->m);
            st_->steps = afe::Json::object();
            st_->path.clear();
            st_->t_start.clear();
            st_->status.clear();
        }
        ImGui::SameLine();
        if (skin::Button(tr("run.open").c_str(), ImVec2(0, 0), false, !running)) {
            auto cs = st_;
            App* ap = &app;
            std::string pid = pid_;
            app.ask_path(tr("run.open_title"), (app.opt.outdir.empty() ? std::string(".") : app.opt.outdir) + "/runs/", [cs, ap, pid](const std::string& p) {
                try {
                    afe::Json r = afe::Json::load(p);
                    if (r.get_string("procedure", "") != pid) throw std::runtime_error(tr("run.other_proc", {r.get_string("procedure", "?")}));
                    std::lock_guard<std::mutex> lk(cs->m);
                    cs->steps = r["steps"];
                    cs->path = p;
                    cs->board = r.get_string("board", "");
                    cs->t_start = r.get_string("t_start", "");
                    cs->status = tr("run.loaded", {fs::path(p).filename().string()});
                } catch (const std::exception& e) {
                    ap->message(tr("run.open_title"), e.what(), skin::DlgIcon::Warn);
                }
            });
        }
        ImGui::SameLine();
        if (skin::Button(tr("run.save").c_str(), ImVec2(0, 0), false, !running && con && steps.size() > 0)) save(app);
        ImGui::SameLine();
        if (skin::Button(tr("run.report").c_str(), ImVec2(0, 0), false, !running && !path.empty())) {
            try {
                std::string out = afe::report::write(path, "", *afe::current_lang());
                app.show_document(tr("run.report"), out);
            } catch (const std::exception& e) {
                app.message(tr("run.report"), e.what(), skin::DlgIcon::Warn);
            }
        }
        ImGui::SameLine();
        ImGui::TextDisabled("%s", (running ? (current.empty() ? status : tr("run.running", {current})) : status).c_str());
        ImGui::Separator();

        // ---- step list | step detail
        float h = ImGui::GetContentRegionAvail().y;
        ImGui::BeginChild("##steps", ImVec2(skin::px(300), h), ImGuiChildFlags_Borders | ImGuiChildFlags_ResizeX);
        if (ImGui::BeginTable("##stl", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingFixedFit)) {
            ImGui::TableSetupColumn("#");
            ImGui::TableSetupColumn(tr("res.col_verdict").c_str());
            ImGui::TableSetupColumn(tr("rep.col_title").c_str(), ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableHeadersRow();
            for (std::size_t i = 0; i < defs.size(); ++i) {
                const std::string sid = defs[i]["id"].as_string();
                const afe::Json* e = steps.find(sid);
                std::string v = e ? e->get_string("status", "") : "";
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::PushID(static_cast<int>(i));
                if (skin::Selectable(fmt("%zu", i + 1).c_str(), sel_ == static_cast<int>(i), ImGuiSelectableFlags_SpanAllColumns)) sel_ = static_cast<int>(i);
                ImGui::PopID();
                ImGui::TableNextColumn();
                if (sid == current) ImGui::TextUnformatted(tr("run.now").c_str());
                else if (e) ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(verdict_color(v)), "%s", verdict_label(v).c_str());
                else ImGui::TextDisabled("-");
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(tx(defs[i].get_string("title", sid)).c_str());
            }
            ImGui::EndTable();
        }
        ImGui::EndChild();
        ImGui::SameLine();
        ImGui::BeginChild("##detail", ImVec2(0, h), ImGuiChildFlags_Borders);
        if (sel_ >= 0 && sel_ < static_cast<int>(defs.size())) detail(defs[static_cast<std::size_t>(sel_)], steps);
        ImGui::EndChild();
    }

private:
    std::string pid_, error_;
    std::shared_ptr<RunState> st_;
    int sel_ = -1;
    char note_[512] = "";
    std::string note_for_;

    void detail(const afe::Json& d, const afe::Json& steps) {
        const std::string sid = d["id"].as_string();
        const afe::Json* e = steps.find(sid);
        ImGui::PushFont(skin::fonts().bold);
        ImGui::TextWrapped("%s", tx(d.get_string("title", sid)).c_str());
        ImGui::PopFont();
        std::string kind = d.get_string("kind", "auto");
        ImGui::TextDisabled("%s", (sid + "  " + tr(kind == "manual" ? "run.manual" : "run.auto")).c_str());
        if (std::string t = d.get_string("text", ""); !t.empty()) ImGui::TextWrapped("%s", tx(t).c_str());
        if (std::string c = d.get_string("confirm", ""); !c.empty()) {
            ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(skin::pal().accent_warn), "%s", tr("rep.confirm", {tx(c)}).c_str());
        }
        if (const afe::Json* a = d.find("action"); a && a->is_string()) ImGui::TextDisabled("%s", tr("run.action", {a->as_string()}).c_str());
        // manual readings with their limits
        if (const afe::Json* ms = d.find("measure"); ms && ms->is_array() && ms->size()) {
            ImGui::SeparatorText(tr("run.readings").c_str());
            for (const auto& m : ms->as_array()) {
                std::string key = m["key"].as_string();
                const afe::Limit* lim = limit_of(key);
                std::string prompt = m.get_string("prompt", lim ? lim->desc : key);
                std::string unit = m.get_string("unit", lim ? lim->unit : "");
                std::string line = "[M] " + tx(prompt) + (unit.empty() ? "" : " (" + unit + ")");
                if (lim) line += ":  " + afe::current_lang()->localize_numbers(lim->window());
                ImGui::BulletText("%s", line.c_str());
                if (e)
                    if (const afe::Json* vals = e->find("values"))
                        if (const afe::Json* v = vals->find(m.get_string("label", key)))
                            ImGui::SameLine(), ImGui::TextUnformatted(("= " + (v->is_number() ? afe::current_lang()->fmt_g(v->as_double()) : std::string("-")) + " " + unit).c_str());
            }
        }
        if (!e) {
            ImGui::TextDisabled("%s", tr("rep.not_run").c_str());
            return;
        }
        // verdicts
        const afe::Json& vs = (*e)["verdicts"];
        if (vs.size() && ImGui::BeginTable("##vd", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders)) {
            ImGui::TableSetupColumn(tr("res.col_check").c_str());
            ImGui::TableSetupColumn(tr("col.value").c_str());
            ImGui::TableSetupColumn(tr("res.col_limit").c_str());
            ImGui::TableSetupColumn(tr("res.col_verdict").c_str());
            ImGui::TableHeadersRow();
            for (const auto& v : vs.as_array()) {
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::TextWrapped("%s", tx(v.get_string("label", v.get_string("key", ""))).c_str());
                ImGui::TableNextColumn();
                const afe::Json* val = v.find("value");
                std::string vt = !val || val->is_null() ? "-" : val->is_number() ? afe::current_lang()->fmt_g(val->as_double()) : afe::jsonable_text(*val);
                ImGui::TextUnformatted((vt + " " + v.get_string("unit", "")).c_str());
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(afe::current_lang()->localize_numbers(v.get_string("window", "")).c_str());
                ImGui::TableNextColumn();
                std::string vd = v.get_string("verdict", "");
                ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(verdict_color(vd)), "%s", verdict_label(vd).c_str());
            }
            ImGui::EndTable();
        }
        if (std::string n = e->get_string("note", ""); !n.empty()) ImGui::TextWrapped("%s", afe::current_lang()->tx_list(n).c_str());
        for (const auto& r : (*e)["results"].as_array())
            ImGui::BulletText("%s", (r.get_string("func", "") + " " + tx(r.get_string("title", "")) + ": " + verdict_label(r.get_string("verdict", ""))).c_str());
        // operator note, saved with the run
        if (note_for_ != sid) {
            note_for_ = sid;
            std::snprintf(note_, sizeof note_, "%s", e->get_string("op_note", "").c_str());
        }
        ImGui::SeparatorText(tr("run.op_note").c_str());
        if (ImGui::InputTextMultiline("##opnote", note_, sizeof note_, ImVec2(-1, skin::px(54)))) {
            std::lock_guard<std::mutex> lk(st_->m);
            if (st_->steps.find(sid)) st_->steps[sid]["op_note"] = std::string(note_);
        }
    }

    // a step marked skipped by the operator (no board access)
    void skip(const afe::Json& d) {
        std::lock_guard<std::mutex> lk(st_->m);
        afe::Json e = afe::Json::object();
        e["status"] = afe::SKIPPED;
        e["verdicts"] = afe::Json::array();
        e["results"] = afe::Json::array();
        e["values"] = afe::Json::object();
        e["note"] = "skipped by the operator";
        st_->steps[d["id"].as_string()] = e;
        st_->status = tr("run.skipped", {d["id"].as_string()});
    }

    // the run object of a job, from the shared state
    static afe::Run make_run(const std::shared_ptr<RunState>& cs, afe::Session& s) {
        std::lock_guard<std::mutex> lk(cs->m);
        afe::Run run(cs->proc, s);
        run.steps = cs->steps;
        run.path = cs->path;
        if (!cs->t_start.empty()) run.t_start = cs->t_start;
        return run;
    }
    static void save_run(const std::shared_ptr<RunState>& cs, afe::Run& run, afe::Session& s) {
        if (s.outdir.empty()) return;
        run.save((fs::path(s.outdir) / "runs").string());
        std::lock_guard<std::mutex> lk(cs->m);
        cs->path = run.path;
        cs->t_start = run.t_start;
    }

    void save(App& app) {
        auto cs = st_;
        app.board(role).post(tr("job.save_run"), [cs](BoardCtx& c) {
            afe::Run run = make_run(cs, c.s());
            save_run(cs, run, c.s());
            std::lock_guard<std::mutex> lk(cs->m);
            cs->status = cs->path.empty() ? tr("run.not_saved") : tr("run.saved", {fs::path(cs->path).filename().string()});
        });
    }

    void start(App& app, std::vector<std::string> ids) {
        if (ids.empty()) return;
        {
            std::lock_guard<std::mutex> lk(st_->m);
            st_->running = true;
            st_->pause = false;
            st_->status.clear();
        }
        auto cs = st_;
        app.board(role).post(tr("job.procedure", {pid_}), [cs, ids](BoardCtx& c) {
            struct Done {   // running = false however the job ends (Cancel, an error)
                std::shared_ptr<RunState> cs;
                ~Done() {
                    std::lock_guard<std::mutex> lk(cs->m);
                    cs->running = false;
                    cs->current.clear();
                }
            } done{cs};
            afe::ProcedureRunner pr(c.s(), !c.s().outdir.empty());
            afe::Run run = make_run(cs, c.s());
            for (const auto& sid : ids) {
                afe::Json def;
                {
                    std::lock_guard<std::mutex> lk(cs->m);
                    if (cs->pause) {
                        cs->pause = false;
                        cs->status = tr("run.paused", {sid});
                        break;
                    }
                    cs->current = sid;
                    for (const auto& d : cs->proc["steps"].as_array())
                        if (d["id"].as_string() == sid) def = d;
                }
                if (!def.is_object()) continue;
                c.info(tr("run.step_log", {sid}));
                afe::Json e;
                try {
                    e = pr.step(def);
                } catch (const afe::Cancelled&) {
                    std::lock_guard<std::mutex> lk(cs->m);
                    cs->status = tr("run.cancelled", {sid});
                    throw;
                }
                {
                    std::lock_guard<std::mutex> lk(cs->m);
                    if (const afe::Json* old = cs->steps.find(sid))
                        if (std::string n = old->get_string("op_note", ""); !n.empty()) e["op_note"] = n;
                    cs->steps[sid] = e;
                }
                run = make_run(cs, c.s());
                save_run(cs, run, c.s());
                c.publish();
            }
            std::lock_guard<std::mutex> lk(cs->m);
            if (cs->status.empty()) cs->status = tr("run.finished", {verdict_label(run.verdict())});
        });
    }
};

}  // namespace

std::unique_ptr<Window> make_runner(const std::string& role, const std::string& pid) { return std::make_unique<RunnerWindow>(role, pid); }

}  // namespace afeui::ui
