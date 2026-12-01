// console.cpp - register console (3.2): map browser with fields, units and converted
// values (R1), field / raw edits with optional read-back and pulse buttons (R2), the raw
// terminal "W 0D 02 / R 0E / D 0 0 100" (R3), a watch list with change highlighting (R4),
// the reset-value check (R5).
#include <algorithm>
#include <cstdlib>
#include <mutex>
#include <sstream>

#include "afe/regmap.hpp"
#include "ui/windows.hpp"

namespace afeui::ui {

namespace {

std::string access_name(afe::regmap::Access a) {
    switch (a) {
    case afe::regmap::Access::RW: return "RW";
    case afe::regmap::Access::RO: return "RO";
    case afe::regmap::Access::WO: return "WO";
    case afe::regmap::Access::Pulse: return tr("con.action");
    }
    return "?";
}

struct Term {
    std::mutex m;
    std::vector<std::string> lines;
    void add(std::string s) {
        std::lock_guard<std::mutex> lk(m);
        lines.push_back(std::move(s));
        if (lines.size() > 2000) lines.erase(lines.begin(), lines.begin() + 500);
    }
};

std::vector<std::uint32_t> parse_nums(std::istringstream& in) {
    std::vector<std::uint32_t> v;
    std::string t;
    while (in >> t) v.push_back(static_cast<std::uint32_t>(std::strtoul(t.c_str(), nullptr, 16)));
    return v;
}

class Console : public Window {
public:
    explicit Console(const std::string& rl) : Window(rl + ":console", rl), term_(std::make_shared<Term>()) {}
    std::string title() const override { return tr("win.console", {role}); }
    skin::Icon icon() const override { return skin::Icon::Console; }
    ImVec2 default_size() const override { return ImVec2(skin::px(700), skin::px(600)); }

    void body(App& app) override {
        const BoardSnapshot& s = app.snapshot(role);
        if (block_.empty()) block_ = s.block.empty() ? "TX" : s.block;
        ImGui::TextUnformatted(tr("con.block").c_str());
        ImGui::SameLine();
        for (const char* b : afe::emu::AioBoard::ORDER) {
            std::string label = std::string(b) + (s.block == b ? " *" : "");
            if (skin::Radio(label.c_str(), block_ == b)) {
                block_ = b;
                sel_.clear();
            }
            ImGui::SameLine();
        }
        skin::Checkbox(tr("con.read_back").c_str(), &verify_);
        if (ImGui::BeginTabBar("##console")) {
            if (ImGui::BeginTabItem((tr("con.tab_regs") + "###regs").c_str())) {
                registers(app, s);
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem((tr("con.tab_term") + "###term").c_str())) {
                terminal(app, s);
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem((tr("con.tab_watch") + "###watch").c_str())) {
                watch(app, s);
                ImGui::EndTabItem();
            }
            ImGui::EndTabBar();
        }
    }

private:
    void registers(App& app, const BoardSnapshot& s) {
        BlockView v(app, role, block_);
        v.banner();
        v.end();
        const auto& rb = v.rb;
        float h = ImGui::GetContentRegionAvail().y;
        ImGui::BeginChild("##regs", ImVec2(skin::px(250), h), ImGuiChildFlags_Borders);
        if (ImGui::BeginTable("##reglist", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY)) {
            ImGui::TableSetupColumn(tr("con.col_addr").c_str(), ImGuiTableColumnFlags_WidthFixed);
            ImGui::TableSetupColumn(tr("col.register").c_str());
            ImGui::TableSetupColumn(tr("col.value").c_str(), ImGuiTableColumnFlags_WidthFixed);
            ImGui::TableHeadersRow();
            for (const auto& r : rb.registers) {
                std::string n(r.name);
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(hex(r.addr, 2).c_str());
                ImGui::TableNextColumn();
                if (skin::Selectable(n.c_str(), sel_ == n, ImGuiSelectableFlags_SpanAllColumns)) sel_ = n;
                ImGui::TableNextColumn();
                ImGui::PushFont(skin::fonts().mono);
                auto val = s.reg(block_, n);
                ImGui::TextUnformatted(r.access == afe::regmap::Access::WO ? "wo" : val ? hex(*val, r.nbytes() * 2).c_str() : "-");
                ImGui::PopFont();
            }
            ImGui::EndTable();
        }
        ImGui::EndChild();
        ImGui::SameLine();
        ImGui::BeginChild("##fields", ImVec2(0, h));
        if (sel_.empty()) sel_ = std::string(rb.registers[1].name);
        const auto* R = afe::regmap::find_register(rb, sel_);
        if (!R) {
            ImGui::EndChild();
            return;
        }
        bool live = s.live(block_);
        auto val = s.reg(block_, sel_);
        ImGui::PushFont(skin::fonts().bold);
        ImGui::TextUnformatted(tr("con.reg_head", {std::string(R->name), hex(R->addr, 2), R->width, access_name(R->access)}).c_str());
        ImGui::PopFont();
        if (!R->doc.empty()) ImGui::TextWrapped("%s", std::string(R->doc).c_str());
        if (R->has_reset) ImGui::TextUnformatted(tr("con.reset", {hex(R->reset, R->nbytes() * 2)}).c_str());
        if (ImGui::BeginTable("##flds", 5, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH)) {
            ImGui::TableSetupColumn(tr("con.col_field").c_str());
            ImGui::TableSetupColumn(tr("con.col_bits").c_str(), ImGuiTableColumnFlags_WidthFixed);
            ImGui::TableSetupColumn(tr("con.col_acc").c_str(), ImGuiTableColumnFlags_WidthFixed);
            ImGui::TableSetupColumn(tr("col.value").c_str(), ImGuiTableColumnFlags_WidthFixed, skin::px(150));
            ImGui::TableSetupColumn(tr("col.meaning").c_str());
            ImGui::TableHeadersRow();
            for (const auto& f : R->fields) {
                std::string fn(f.name);
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(fn.c_str());
                if (!f.doc.empty() && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", std::string(f.doc).c_str());
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(f.msb == f.lsb ? fmt("%d", f.msb).c_str() : fmt("%d:%d", f.msb, f.lsb).c_str());
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(access_name(f.access).c_str());
                ImGui::TableNextColumn();
                std::uint32_t fv = val ? f.get(*val) : 0;
                ImGui::PushID(fn.c_str());
                if (f.access == afe::regmap::Access::Pulse) {
                    if (skin::Button(tr("con.pulse").c_str(), ImVec2(0, 0), false, live)) {
                        std::string b = block_, r = sel_;
                        app.board(role).post(b + ": pulse " + r + "." + fn, [b, r, fn](BoardCtx& c) { c.s().driver(b).pulse(r, fn); });
                    }
                } else if (f.access == afe::regmap::Access::RW) {
                    if (!live) ImGui::BeginDisabled();
                    if (!f.enums.empty()) {
                        ImGui::SetNextItemWidth(-1);
                        if (ImGui::BeginCombo("##e", afe::regmap::label(f, fv).c_str())) {
                            for (const auto& e : f.enums)
                                if (skin::Selectable(std::string(e.name).c_str(), e.value == fv)) set_field(app, fn, e.value);
                            ImGui::EndCombo();
                        }
                    } else {
                        int x = static_cast<int>(fv);
                        if (input_int("##v", &x, 1, skin::px(146)))
                            set_field(app, fn, static_cast<std::uint32_t>(std::max(0, x)));
                    }
                    if (!live) ImGui::EndDisabled();
                } else {
                    ImGui::TextUnformatted(val ? std::to_string(fv).c_str() : "-");
                }
                ImGui::PopID();
                ImGui::TableNextColumn();
                if (val && f.unit) ImGui::TextUnformatted(fmt("%.4g %s", fv * f.scale + f.offset, f.unit).c_str());
                else if (val && !f.enums.empty()) ImGui::TextUnformatted(afe::regmap::label(f, fv).c_str());
            }
            ImGui::EndTable();
        }
        ImGui::Separator();
        // raw value of the register (R2)
        ImGui::TextUnformatted(tr("con.raw").c_str());
        ImGui::SameLine();
        ImGui::SetNextItemWidth(skin::px(110));
        bool enter = ImGui::InputText("##raw", raw_, sizeof raw_, ImGuiInputTextFlags_CharsHexadecimal | ImGuiInputTextFlags_EnterReturnsTrue);
        ImGui::SameLine();
        bool wr = R->access != afe::regmap::Access::RO;
        if ((skin::Button(tr("con.write").c_str(), ImVec2(0, 0), false, live && wr) || (enter && live && wr)) && *raw_) {
            std::uint32_t x = static_cast<std::uint32_t>(std::strtoul(raw_, nullptr, 16));
            std::string b = block_, r = sel_;
            bool ver = verify_ && R->access == afe::regmap::Access::RW;
            app.board(role).post(b + ": " + r + " = " + hex(x, 2) + "h", [b, r, x, ver](BoardCtx& c) { c.s().driver(b).write(r, x, ver); });
        }
        ImGui::SameLine();
        if (skin::Button(tr("con.read").c_str(), ImVec2(0, 0), false, live)) {
            std::string b = block_, r = sel_;
            app.board(role).post(tr("job.read", {b, r}), [b, r](BoardCtx& c) { c.s().driver(b).read({r}); });
        }
        ImGui::SameLine();
        if (skin::Button(tr("con.watch").c_str(), ImVec2(0, 0), false, true)) add_watch(block_, sel_);
        ImGui::Separator();
        if (skin::Button(tr("con.reset_values").c_str(), ImVec2(0, 0), false, s.connected())) app.run_function(role, "reset_check", afe::Json::object(), tr("job.reset_values"));
        ImGui::SameLine();
        if (skin::Button(tr("con.read_all").c_str(), ImVec2(0, 0), false, live)) {
            std::string b = block_;
            app.board(role).post(tr("job.read_all", {b}), [b](BoardCtx& c) { c.s().driver(b).read(); });
        }
        ImGui::EndChild();
    }

    void set_field(App& app, const std::string& fn, std::uint32_t v) {
        std::string b = block_, r = sel_;
        bool ver = verify_;
        app.board(role).post(b + ": " + r + "." + fn + " = " + std::to_string(v), [b, r, fn, v, ver](BoardCtx& c) {
            c.s().driver(b).set(r, {{fn, afe::FieldValue(static_cast<std::int64_t>(v))}}, ver);
        });
    }

    void terminal(App& app, const BoardSnapshot& s) {
        ImGui::TextWrapped("%s", tr("con.term_help").c_str());
        float h = ImGui::GetContentRegionAvail().y - ImGui::GetFrameHeightWithSpacing() - skin::px(4);
        ImGui::BeginChild("##term", ImVec2(0, h), ImGuiChildFlags_Borders);
        ImGui::PushFont(skin::fonts().mono);
        {
            std::lock_guard<std::mutex> lk(term_->m);
            for (const auto& l : term_->lines) ImGui::TextUnformatted(l.c_str());
            if (term_->lines.size() != shown_) {
                ImGui::SetScrollHereY(1.0f);
                shown_ = term_->lines.size();
            }
        }
        ImGui::PopFont();
        ImGui::EndChild();
        ImGui::SetNextItemWidth(-skin::px(70));
        bool go = ImGui::InputText("##cmd", cmd_, sizeof cmd_, ImGuiInputTextFlags_EnterReturnsTrue);
        ImGui::SameLine();
        go |= skin::Button(tr("con.send").c_str(), ImVec2(skin::px(64), 0), true, s.connected());
        if (go && *cmd_ && s.connected()) {
            std::string line = cmd_;
            cmd_[0] = 0;
            ImGui::SetKeyboardFocusHere(-1);
            auto t = term_;
            t->add("> " + line);
            app.board(role).post("raw " + line, [t, line](BoardCtx& c) {
                std::istringstream in(line);
                std::string op;
                in >> op;
                auto nums = parse_nums(in);
                char k = op.empty() ? 0 : static_cast<char>(std::toupper(static_cast<unsigned char>(op[0])));
                if (k == 'W' && nums.size() == 2) {
                    c.link->write_raw(static_cast<std::uint8_t>(nums[0]), static_cast<std::uint8_t>(nums[1]));
                    t->add("  ok");
                } else if (k == 'R' && !nums.empty()) {
                    const auto& b = c.link->identify();
                    std::vector<std::uint8_t> a;
                    for (auto n : nums) a.push_back(static_cast<std::uint8_t>(n));
                    auto r = c.link->read_bytes(b, a, false);
                    std::string o = "  ";
                    for (auto x : r) o += hex(x, 2) + " ";
                    t->add(o);
                } else if (k == 'D' && nums.size() >= 2) {
                    std::uint32_t off = nums.size() == 3 ? (nums[0] | (nums[1] << 8)) : nums[0];
                    std::uint32_t n = nums.back();
                    auto w = c.link->dump(off, std::min<std::uint32_t>(n, 8192));
                    for (std::size_t i = 0; i < w.size(); i += 8) {
                        std::string o = "  " + hex(static_cast<std::uint32_t>(off + i), 4) + ":";
                        for (std::size_t j = i; j < w.size() && j < i + 8; ++j) o += " " + hex(w[j], 8);
                        t->add(o);
                    }
                } else {
                    t->add("  " + tr("con.term_usage"));
                }
            });
        }
    }

    void add_watch(const std::string& b, const std::string& r) {
        for (const auto& w : watch_)
            if (w.block == b && w.reg == r) return;
        watch_.push_back({b, r, 0, 0, -1e9, false});
    }

    void watch(App& app, const BoardSnapshot& s) {
        (void)app;
        if (watch_.empty()) ImGui::TextWrapped("%s", tr("con.watch_help").c_str());
        if (ImGui::BeginTable("##watch", 5, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders)) {
            ImGui::TableSetupColumn(tr("col.register").c_str());
            ImGui::TableSetupColumn(tr("col.value").c_str());
            ImGui::TableSetupColumn(tr("con.col_prev").c_str());
            ImGui::TableSetupColumn(tr("con.col_changed").c_str());
            ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed);
            ImGui::TableHeadersRow();
            int del = -1;
            for (std::size_t i = 0; i < watch_.size(); ++i) {
                auto& w = watch_[i];
                auto v = s.reg(w.block, w.reg);
                if (v && (!w.seen || *v != w.value)) {
                    if (w.seen) {
                        w.prev = w.value;
                        w.t_change = s.t_now;
                    }
                    w.value = *v;
                    w.seen = true;
                }
                bool hot = s.t_now - w.t_change < 1.0;
                ImGui::TableNextRow();
                if (hot) ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0, IM_COL32(255, 255, 0, 255));
                ImGui::TableNextColumn();
                ImGui::TextUnformatted((w.block + "." + w.reg).c_str());
                ImGui::TableNextColumn();
                ImGui::PushFont(skin::fonts().mono);
                ImGui::TextUnformatted(w.seen ? fmt("%Xh = %u", w.value, w.value).c_str() : "-");
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(w.t_change > -1e8 ? fmt("%Xh", w.prev).c_str() : "");
                ImGui::PopFont();
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(w.t_change > -1e8 ? tr("con.ago", {s.t_now - w.t_change}).c_str() : "");
                ImGui::TableNextColumn();
                ImGui::PushID(static_cast<int>(i));
                if (skin::Button("x", ImVec2(skin::px(24), 0))) del = static_cast<int>(i);
                ImGui::PopID();
            }
            ImGui::EndTable();
            if (del >= 0) watch_.erase(watch_.begin() + del);
        }
    }

    struct Watch {
        std::string block, reg;
        std::uint32_t value, prev;
        double t_change;
        bool seen;
    };
    std::string block_, sel_;
    bool verify_ = true;
    char raw_[16] = "";
    char cmd_[128] = "";
    std::shared_ptr<Term> term_;
    std::size_t shown_ = 0;
    std::vector<Watch> watch_;
};

}  // namespace

std::unique_ptr<Window> make_console(const std::string& role) { return std::make_unique<Console>(role); }

}  // namespace afeui::ui
