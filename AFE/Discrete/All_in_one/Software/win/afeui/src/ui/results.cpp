// results.cpp - one Result of a function: verdicts with limits and windows, derived
// values, notes, the data table and a plot of chosen columns (the plots of T8, X9, X10,
// P5-P9, D5-D9, X-1..X-4).  A capture result opens the capture viewer; a saved result
// writes its HTML report (Q3) next to the JSON and opens it.
#include <algorithm>
#include <cmath>

#include "afe/report.hpp"
#include "afe/results.hpp"
#include "implot.h"
#include "ui/windows.hpp"

namespace afeui::ui {

namespace {

ImU32 verdict_col(const std::string& v) {
    const skin::Palette& p = skin::pal();
    if (v == afe::PASS) return p.accent_ok;
    if (v == afe::FAIL) return p.accent_bad;
    if (v == afe::MARGINAL) return p.accent_warn;
    return p.text_disabled;
}

std::string cell(const afe::Json& v) {
    if (v.is_null()) return "";
    if (v.is_number() && !v.is_int()) return afe::current_lang()->fmt_g(v.as_double(), 6);
    return afe::jsonable_text(v);
}

class ResultWindow : public Window {
public:
    ResultWindow(const std::string& rl, afe::ResultPtr r, int seq) : Window("result:" + std::to_string(seq), rl), r_(std::move(r)) {
        // default plot: first numeric column as x, the next numeric one(s) as y
        std::vector<int> num;
        for (std::size_t c = 0; c < r_->columns.size(); ++c) {
            bool any = false;
            for (const auto& row : r_->rows)
                if (c < row.size() && row[c].is_number()) {
                    any = true;
                    break;
                }
            if (any) num.push_back(static_cast<int>(c));
        }
        if (!num.empty()) x_ = num[0];
        ys_.assign(r_->columns.size(), false);
        if (num.size() > 1) ys_[static_cast<std::size_t>(num.back())] = true;
        numeric_ = num;
    }
    std::string title() const override {
        return (role.empty() ? "" : role + ": ") + r_->func + " " + tx(r_->title);
    }
    skin::Icon icon() const override { return skin::Icon::Results; }
    ImVec2 default_size() const override { return ImVec2(skin::px(620), skin::px(520)); }

    void body(App& app) override {
        const afe::Result& r = *r_;
        std::string v = r.verdict();
        skin::Lamp("", true, verdict_col(v), true);
        ImGui::SameLine(0, skin::px(6));
        ImGui::PushFont(skin::fonts().bold);
        ImGui::TextUnformatted((tx(r.title) + " - " + verdict_label(v)).c_str());
        ImGui::PopFont();
        ImGui::TextUnformatted(((r.board ? *r.board : std::string()) + (r.block ? tr("res.block", {*r.block}) : std::string())).c_str());
        if (r.path) ImGui::TextDisabled("%s", tr("res.saved", {*r.path}).c_str());
        if (!r.words.empty()) {
            if (skin::Button(tr("res.open_capture").c_str(), ImVec2(0, 0), true))
                app.open_capture(role, r.words, r.meta, r.func + " " + tx(r.title));
            ImGui::SameLine();
        }
        if (r.path && skin::Button(tr("run.report").c_str())) {   // Q3: printable HTML in the UI language
            try {
                app.show_document(tr("run.report"), afe::report::write(*r.path, "", *afe::current_lang()));
            } catch (const std::exception& e) {
                app.message(tr("run.report"), e.what(), skin::DlgIcon::Warn);
            }
        }
        if (!r.path && skin::Button(tr("dlg.save").c_str())) {
            try {
                r_->save(app.opt.outdir);
            } catch (const std::exception& e) {
                app.message(tr("res.save_title"), e.what(), skin::DlgIcon::Warn);
            }
        }
        if (ImGui::BeginTabBar("##res")) {
            if (!numeric_.empty() && r.rows.size() > 1 && ImGui::BeginTabItem((tr("res.plot") + "###plot").c_str())) {
                plot();
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem((tr("res.verdicts") + "###verdicts").c_str())) {
                verdicts();
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem((tr("res.data", {r.rows.size()}) + "###data").c_str())) {
                table();
                ImGui::EndTabItem();
            }
            ImGui::EndTabBar();
        }
    }

private:
    void plot() {
        const afe::Result& r = *r_;
        ImGui::SetNextItemWidth(skin::px(150));
        if (ImGui::BeginCombo("x", r.columns[static_cast<std::size_t>(x_)].c_str())) {
            for (int c : numeric_)
                if (skin::Selectable(r.columns[static_cast<std::size_t>(c)].c_str(), c == x_)) x_ = c;
            ImGui::EndCombo();
        }
        ImGui::SameLine();
        ImGui::TextUnformatted("y:");
        for (int c : numeric_) {
            if (c == x_) continue;
            ImGui::SameLine();
            bool b = ys_[static_cast<std::size_t>(c)];
            if (skin::Checkbox(r.columns[static_cast<std::size_t>(c)].c_str(), &b)) ys_[static_cast<std::size_t>(c)] = b;
        }
        if (ImPlot::BeginPlot("##rplot", ImVec2(-1, -1), ImPlotFlags_NoMenus)) {
            ImPlot::SetupAxes(r.columns[static_cast<std::size_t>(x_)].c_str(), nullptr, ImPlotAxisFlags_AutoFit, ImPlotAxisFlags_AutoFit);
            for (int c : numeric_) {
                if (c == x_ || !ys_[static_cast<std::size_t>(c)]) continue;
                std::vector<double> xs, ys;
                for (const auto& row : r.rows) {
                    auto xc = static_cast<std::size_t>(x_), yc = static_cast<std::size_t>(c);
                    if (xc < row.size() && yc < row.size() && row[xc].is_number() && row[yc].is_number()) {
                        xs.push_back(row[xc].as_double());
                        ys.push_back(row[yc].as_double());
                    }
                }
                ImPlot::PlotLine(r.columns[static_cast<std::size_t>(c)].c_str(), xs.data(), ys.data(), static_cast<int>(xs.size()),
                                 plot_spec(0, true));
            }
            ImPlot::EndPlot();
        }
    }

    void verdicts() {
        const afe::Result& r = *r_;
        if (!r.verdicts.empty() && ImGui::BeginTable("##verd", 5, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders)) {
            ImGui::TableSetupColumn(tr("res.col_check").c_str());
            ImGui::TableSetupColumn(tr("col.value").c_str());
            ImGui::TableSetupColumn(tr("res.col_limit").c_str());
            ImGui::TableSetupColumn(tr("res.col_verdict").c_str());
            ImGui::TableSetupColumn(tr("res.col_source").c_str());
            ImGui::TableHeadersRow();
            for (const auto& v : r.verdicts) {
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(tx(v.get_string("label", v.get_string("key", ""))).c_str());
                ImGui::TableNextColumn();
                const afe::Json* val = v.find("value");
                ImGui::TextUnformatted(((val ? cell(*val) : "") + " " + v.get_string("unit", "")).c_str());
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(v.get_string("window", "").c_str());
                ImGui::TableNextColumn();
                std::string vd = v.get_string("verdict", "");
                ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(verdict_col(vd)), "%s", verdict_label(vd).c_str());
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(v.get_string("src", "").c_str());
            }
            ImGui::EndTable();
        }
        if (r.derived.is_object() && r.derived.size()) {
            ImGui::SeparatorText(tr("res.derived").c_str());
            for (const auto& [k, val] : r.derived.as_object()) {
                std::string t = cell(val);
                if (t.size() > 160) t = t.substr(0, 160) + " ...";
                ImGui::TextWrapped("%s = %s", k.c_str(), t.c_str());
            }
        }
        if (!r.notes.empty()) {
            ImGui::SeparatorText(tr("res.notes").c_str());
            for (const auto& n : r.notes) ImGui::TextWrapped("%s", tx(n).c_str());
        }
        if (!r.sub.empty()) {
            ImGui::SeparatorText(tr("res.sub").c_str());
            for (const auto& s : r.sub) ImGui::TextUnformatted((s->func + " " + tx(s->title) + ": " + verdict_label(s->verdict())).c_str());
        }
    }

    void table() {
        const afe::Result& r = *r_;
        if (r.columns.empty()) return;
        int nc = static_cast<int>(std::min<std::size_t>(r.columns.size(), 64));
        ImGui::PushFont(skin::fonts().mono);
        if (ImGui::BeginTable("##data", nc, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders | ImGuiTableFlags_ScrollY | ImGuiTableFlags_ScrollX,
                              ImGui::GetContentRegionAvail())) {
            ImGui::TableSetupScrollFreeze(0, 1);
            for (int c = 0; c < nc; ++c) ImGui::TableSetupColumn(r.columns[static_cast<std::size_t>(c)].c_str());
            ImGui::TableHeadersRow();
            ImGuiListClipper clip;
            clip.Begin(static_cast<int>(r.rows.size()));
            while (clip.Step())
                for (int i = clip.DisplayStart; i < clip.DisplayEnd; ++i) {
                    ImGui::TableNextRow();
                    const auto& row = r.rows[static_cast<std::size_t>(i)];
                    for (int c = 0; c < nc; ++c) {
                        ImGui::TableNextColumn();
                        if (static_cast<std::size_t>(c) < row.size()) ImGui::TextUnformatted(cell(row[static_cast<std::size_t>(c)]).c_str());
                    }
                }
            ImGui::EndTable();
        }
        ImGui::PopFont();
    }

    afe::ResultPtr r_;
    int x_ = 0;
    std::vector<bool> ys_;
    std::vector<int> numeric_;
};

}  // namespace

std::unique_ptr<Window> make_result(const std::string& role, const afe::ResultPtr& r, int seq) {
    return std::make_unique<ResultWindow>(role, r, seq);
}

}  // namespace afeui::ui
