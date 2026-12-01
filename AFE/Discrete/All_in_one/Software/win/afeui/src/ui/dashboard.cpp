// dashboard.cpp - status dashboard (C6): the carrier LEDs LD0-LD7 reconstructed from the
// status registers, poll rate and link statistics, the link check (C7) and the register
// integrity check after a reconnect (C12), for both boards.
#include <algorithm>

#include "afe/regmap.hpp"
#include "ui/windows.hpp"

namespace afeui::ui {

namespace {

class Dashboard : public Window {
public:
    Dashboard() : Window("dashboard", "") {}
    std::string title() const override { return tr("win.dashboard"); }
    skin::Icon icon() const override { return skin::Icon::Dashboard; }
    ImVec2 default_size() const override { return ImVec2(skin::px(640), skin::px(440)); }

    void body(App& app) override {
        if (ImGui::BeginTable("##boards", 2, ImGuiTableFlags_BordersInnerV)) {
            for (const char* rl : {"A", "B"}) {
                ImGui::TableNextColumn();
                board(app, rl);
            }
            ImGui::EndTable();
        }
    }

private:
    static bool bit(const BoardSnapshot& s, const char* b, const char* reg, const char* f, bool& fresh) {
        auto v = s.reg(b, reg);
        fresh = s.live(b);
        if (!v) return false;
        return afe::regmap::field(afe::regmap::reg(afe::regmap::block(b), reg), f).get(*v) != 0;
    }

    void board(App& app, const char* rl) {
        const BoardSnapshot& s = app.snapshot(rl);
        const skin::Palette& p = skin::pal();
        ImGui::PushFont(skin::fonts().bold);
        ImGui::TextUnformatted((tr("msg.board", {rl}) + "  " + s.serial).c_str());
        ImGui::PopFont();
        ImGui::TextUnformatted(fmt("%s  %s  %.0f Bd", link_state_name(s.link).c_str(), s.port.empty() ? "-" : s.port.c_str(), s.baud).c_str());
        if (!s.connected() && s.link != LinkState::Lost) {
            if (skin::Button(tr("dash.connect", {rl}).c_str())) app.ask_connect(App::index(rl));
            return;
        }
        ImGui::TextUnformatted(tr("dash.selected", {s.block.empty() ? std::string("?") : s.block}).c_str());
        // C11 identify: a TX burst with the driver off (the line stays idle) lights LD1
        if (skin::Button(tr("dash.identify", {rl}).c_str(), ImVec2(0, 0), false, s.connected() && s.busy.empty())) {
            std::string who = rl;
            app.board(rl).post(tr("job.identify"), [who](BoardCtx& c) {
                auto& tx = c.s().tx();
                tx.set("CTRL", {{"DRV_DIS", 1}});
                tx.start("TEST_PACKET", "HS", true, std::nullopt, 0xFFFF);
                bool ok = false;
                try {
                    ok = c.s().op->confirm("Board " + who + " (" + c.s().serial + "): does the TX LED LD1 blink on this board?");
                } catch (...) {
                    tx.idle();
                    throw;
                }
                tx.idle();
                c.info(ok ? tr("dash.identified", {who}) : tr("dash.not_identified", {who}));
            });
        }
        // ---- C6 LEDs (as the carrier shows them; grey text: from a block's shadow, not live)
        skin::BeginGroupBox(tr("dash.leds").c_str());
        struct L {
            const char* name;
            bool on, fresh;
        };
        bool f0 = false, f1 = false, f2 = false, f2b = false, f3 = false, f4 = false, f5 = false;
        std::string sel = s.block.empty() ? "TX" : s.block;
        bool mmcm = bit(s, sel.c_str(), "STATUS", "MMCM_LOCKED", f0);
        bool txa = bit(s, "TX", "STATUS", "TX_ACTIVE", f1);
        bool sq = bit(s, "RX", "STATUS", "SQUELCH_A", f2) || bit(s, "RX", "STATUS", "ARMED", f2b);
        bool lock = bit(s, "PLL", "STATUS", "PLL_LOCK", f3);
        bool alive = bit(s, "CDR", "STATUS", "RX_ALIVE", f4);
        auto rxok = s.reg("CDR", "RXOK");
        f5 = s.live("CDR");
        double okr = rxok && f5 ? rate(std::string(rl) + ":dash.RXOK", *rxok, s.t_now, 0xFFFFFF) : 0;
        int sw = 0;
        if (!s.block.empty()) sw = afe::regmap::block(s.block).sw;
        // tr-keys: dash.ld0 dash.ld1 dash.ld2 dash.ld3 dash.ld4 dash.ld5 dash.ld6 dash.ld7
        L leds[] = {{"dash.ld0", mmcm, f0}, {"dash.ld1", txa, f1},  {"dash.ld2", sq, f2},
                    {"dash.ld3", lock, f3}, {"dash.ld4", alive, f4}, {"dash.ld5", okr > 0, f5},
                    {"dash.ld6", (sw & 1) != 0, !s.block.empty()}, {"dash.ld7", (sw & 2) != 0, !s.block.empty()}};
        for (const auto& l : leds) {
            skin::Lamp("", l.on, p.accent_ok, true);
            ImGui::SameLine(0, skin::px(4));
            if (l.fresh) ImGui::TextUnformatted(tr(l.name).c_str());
            else ImGui::TextDisabled("%s", tr(l.name).c_str());
        }
        skin::EndGroupBox();
        // ---- link statistics, C7
        skin::BeginGroupBox(tr("dash.link").c_str());
        ImGui::TextUnformatted(tr("dash.rates", {s.polls_per_s, s.req_per_s}).c_str());
        ImGui::TextUnformatted(tr("dash.bytes", {s.stats.bytes_out, s.stats.bytes_in, s.stats.batches}).c_str());
        ImGui::TextWrapped("%s", tr("dash.errors", {s.stats.timeouts, s.stats.resyncs, s.stats.retries, s.stats.dumps, s.stats.dump_rereads}).c_str());
        if (s.link_check) {
            const auto& c = *s.link_check;
            ImGui::TextWrapped("%s", tr("dash.rtt", {c.rtt_one_ms, c.rtt_batch64_ms}).c_str());
            ImGui::TextWrapped("%s", tr("dash.check", {c.reads, c.errors, c.reads_per_s}).c_str());
        }
        if (skin::Button(tr("dash.link_check").c_str(), ImVec2(0, 0), false, s.connected())) {
            app.board(rl).post(tr("job.link_check"), [](BoardCtx& c) {
                auto lc = c.link->link_check(1000);
                c.info(tr("dash.check_log", {lc.rtt_one_ms, lc.errors}));
            });
        }
        float poll = static_cast<float>(app.board(rl).poll_interval.load() * 1000);
        ImGui::SetNextItemWidth(std::min(skin::px(140), ImGui::GetContentRegionAvail().x - skin::px(60)));
        if (ImGui::SliderFloat(tr("dash.poll").c_str(), &poll, 50, 2000, "%.0f")) app.board(rl).poll_interval = std::max(0.05, poll / 1000.0);
        skin::EndGroupBox();
        // ---- C12
        if (!s.integrity.is_null()) {
            skin::BeginGroupBox(tr("dash.integrity").c_str());
            const auto& d = s.integrity["diffs"];
            if (d.size() == 0) {
                ImGui::TextUnformatted(tr("dash.same", {s.integrity["block"].as_string()}).c_str());
            } else {
                ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(p.accent_bad), "%s",
                                   tr_n("dash.changed", static_cast<double>(d.size()), {s.integrity["block"].as_string(), d.size()}).c_str());
                for (std::size_t i = 0; i < d.size(); ++i)
                    ImGui::TextUnformatted(("  " + tr("dash.was_now", {d[i][0].as_string(), hex(static_cast<std::uint32_t>(d[i][1].as_int()), 1),
                                                                      hex(static_cast<std::uint32_t>(d[i][2].as_int()), 1)})).c_str());
            }
            skin::EndGroupBox();
        }
    }
};

}  // namespace

std::unique_ptr<Window> make_dashboard() { return std::make_unique<Dashboard>(); }

}  // namespace afeui::ui
