// log.cpp - session log (C9): every transaction with the board time, block, direction
// and decoded meaning; filters; export as text.
#include <algorithm>
#include <cstring>
#include <fstream>

#include "ui/windows.hpp"

namespace afeui::ui {

namespace {

class LogWindow : public Window {
public:
    explicit LogWindow(const std::string& rl) : Window(rl + ":log", rl) {}
    std::string title() const override { return tr("win.log", {role}); }
    skin::Icon icon() const override { return skin::Icon::Log; }
    ImVec2 default_size() const override { return ImVec2(skin::px(680), skin::px(420)); }

    void body(App& app) override {
        auto fresh = app.board(role).log_since(pos_);
        entries_.insert(entries_.end(), std::make_move_iterator(fresh.begin()), std::make_move_iterator(fresh.end()));
        if (entries_.size() > 60000) entries_.erase(entries_.begin(), entries_.begin() + 10000);
        if (!fresh.empty()) dirty_ = true;
        // filters
        static const char dirs[] = {'W', 'R', 'D', 'E', 'I'};
        for (int i = 0; i < 5; ++i) {
            char lab[2] = {dirs[i], 0};
            if (i) ImGui::SameLine();
            if (skin::Checkbox(lab, &show_[i])) dirty_ = true;
        }
        ImGui::SameLine(0, skin::px(14));
        if (skin::Checkbox(tr("log.polls").c_str(), &polls_)) dirty_ = true;
        ImGui::SameLine(0, skin::px(14));
        ImGui::SetNextItemWidth(skin::px(150));
        if (ImGui::InputTextWithHint("##find", tr("log.filter").c_str(), find_, sizeof find_)) dirty_ = true;
        ImGui::SameLine();
        if (skin::Button(tr("log.clear").c_str())) {
            app.board(role).clear_log();
            entries_.clear();
            dirty_ = true;
        }
        ImGui::SameLine();
        if (skin::Button(tr("log.export").c_str())) {
            App* ap = &app;
            auto rows = filtered();
            std::vector<LogEntry> copy;
            for (auto i : rows) copy.push_back(entries_[i]);
            app.ask_path(tr("log.export_title"), app.opt.outdir + "/session_" + role + ".log", [ap, copy](const std::string& path) {
                std::ofstream f(path);
                for (const auto& e : copy)
                    f << cfmt("%12.6f %c %-4s %-24s %s\n", e.t, e.dir, e.block.c_str(), e.hex.c_str(), e.text.c_str());
                if (!f) ap->message(tr("log.export_title"), tr("msg.cannot_write", {path}), skin::DlgIcon::Warn);
            });
        }
        if (dirty_) {
            rows_ = filtered();
            dirty_ = false;
        }
        ImGui::PushFont(skin::fonts().mono);
        if (ImGui::BeginTable("##log", 5, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_BordersInnerV,
                              ImGui::GetContentRegionAvail())) {
            ImGui::TableSetupScrollFreeze(0, 1);
            ImGui::TableSetupColumn(tr("log.col_t").c_str(), ImGuiTableColumnFlags_WidthFixed, skin::px(90));
            ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, skin::px(14));
            ImGui::TableSetupColumn(tr("log.col_blk").c_str(), ImGuiTableColumnFlags_WidthFixed, skin::px(34));
            ImGui::TableSetupColumn(tr("log.col_bytes").c_str(), ImGuiTableColumnFlags_WidthFixed, skin::px(130));
            ImGui::TableSetupColumn(tr("col.meaning").c_str());
            ImGui::TableHeadersRow();
            ImGuiListClipper clip;
            clip.Begin(static_cast<int>(rows_.size()));
            while (clip.Step())
                for (int i = clip.DisplayStart; i < clip.DisplayEnd; ++i) {
                    const LogEntry& e = entries_[rows_[static_cast<std::size_t>(i)]];
                    ImGui::TableNextRow();
                    if (e.dir == 'E') ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0, IM_COL32(255, 200, 200, 255));
                    ImGui::TableNextColumn();
                    ImGui::TextUnformatted(fmt("%.6f", e.t).c_str());
                    ImGui::TableNextColumn();
                    char d[2] = {e.dir, 0};
                    ImGui::TextUnformatted(d);
                    ImGui::TableNextColumn();
                    ImGui::TextUnformatted(e.block.c_str());
                    ImGui::TableNextColumn();
                    ImGui::TextUnformatted(e.hex.c_str());
                    ImGui::TableNextColumn();
                    ImGui::TextUnformatted(e.text.c_str());
                }
            if (follow_ && !fresh.empty()) ImGui::SetScrollY(ImGui::GetScrollMaxY() + skin::px(100));
            follow_ = ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - skin::px(4);
            ImGui::EndTable();
        }
        ImGui::PopFont();
    }

private:
    std::vector<std::size_t> filtered() const {
        std::vector<std::size_t> r;
        static const char dirs[] = {'W', 'R', 'D', 'E', 'I'};
        for (std::size_t i = 0; i < entries_.size(); ++i) {
            const auto& e = entries_[i];
            if (e.poll && !polls_ && e.dir != 'E') continue;
            int k = static_cast<int>(std::find(dirs, dirs + 5, e.dir) - dirs);
            if (k < 5 && !show_[k]) continue;
            if (*find_ && e.text.find(find_) == std::string::npos && e.hex.find(find_) == std::string::npos && e.block != find_) continue;
            r.push_back(i);
        }
        return r;
    }
    std::size_t pos_ = 0;
    std::vector<LogEntry> entries_;
    std::vector<std::size_t> rows_;
    bool show_[5] = {true, true, true, true, true};
    bool polls_ = false, dirty_ = true, follow_ = true;
    char find_[64] = "";
};

}  // namespace

std::unique_ptr<Window> make_log(const std::string& role) { return std::make_unique<LogWindow>(role); }

}  // namespace afeui::ui
