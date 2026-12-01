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
    std::string title() const override { return "Status Dashboard"; }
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
        ImGui::TextUnformatted(fmt("Board %s  %s", rl, s.serial.c_str()).c_str());
        ImGui::PopFont();
        ImGui::TextUnformatted(fmt("%s  %s  %.0f Bd", link_state_name(s.link).c_str(), s.port.empty() ? "-" : s.port.c_str(), s.baud).c_str());
        if (!s.connected() && s.link != LinkState::Lost) {
            if (skin::Button(fmt("Connect %s...", rl).c_str())) app.ask_connect(App::index(rl));
            return;
        }
        ImGui::TextUnformatted(fmt("selected: %s", s.block.empty() ? "?" : s.block.c_str()).c_str());
        // C11 identify: a TX burst with the driver off (the line stays idle) lights LD1
        if (skin::Button(fmt("Identify %s (LD1)", rl).c_str(), ImVec2(0, 0), false, s.connected() && s.busy.empty())) {
            std::string who = rl;
            app.board(rl).post("identify", [who](BoardCtx& c) {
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
                c.info(ok ? "board " + who + " identified" : "board " + who + ": LD1 not seen - check the adapter / role assignment");
            });
        }
        // ---- C6 LEDs (as the carrier shows them; grey text: from a block's shadow, not live)
        skin::BeginGroupBox("LEDs");
        struct L {
            const char* name;
            bool on, fresh;
        };
        bool f0, f1, f2, f2b, f3, f4, f5;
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
        L leds[] = {{"LD0 MMCM locked", mmcm, f0}, {"LD1 TX active", txa, f1},  {"LD2 RX squelch / armed", sq, f2},
                    {"LD3 PLL lock", lock, f3},     {"LD4 CDR CLK_RX alive", alive, f4}, {"LD5 CDR packets OK", okr > 0, f5},
                    {"LD6 select[0]", (sw & 1) != 0, !s.block.empty()}, {"LD7 select[1]", (sw & 2) != 0, !s.block.empty()}};
        for (const auto& l : leds) {
            skin::Lamp("", l.on, p.accent_ok, true);
            ImGui::SameLine(0, skin::px(4));
            if (l.fresh) ImGui::TextUnformatted(l.name);
            else ImGui::TextDisabled("%s", l.name);
        }
        skin::EndGroupBox();
        // ---- link statistics, C7
        skin::BeginGroupBox("Link (C7)");
        ImGui::TextUnformatted(fmt("%.1f polls/s   %.0f reads/s", s.polls_per_s, s.req_per_s).c_str());
        ImGui::TextUnformatted(fmt("out %ld B  in %ld B  batches %ld", s.stats.bytes_out, s.stats.bytes_in, s.stats.batches).c_str());
        ImGui::TextWrapped("%s", fmt("timeouts %ld  resyncs %ld  retries %ld  dumps %ld (%ld re-read)", s.stats.timeouts,
                                     s.stats.resyncs, s.stats.retries, s.stats.dumps, s.stats.dump_rereads).c_str());
        if (s.link_check) {
            const auto& c = *s.link_check;
            ImGui::TextWrapped("%s", fmt("RTT: 1 read %.2f ms, 64 reads %.2f ms", c.rtt_one_ms, c.rtt_batch64_ms).c_str());
            ImGui::TextWrapped("%s", fmt("%d reads, %d errors, %.0f reads/s", c.reads, c.errors, c.reads_per_s).c_str());
        }
        if (skin::Button("Link check", ImVec2(0, 0), false, s.connected())) {
            app.board(rl).post("link check", [](BoardCtx& c) {
                auto lc = c.link->link_check(1000);
                c.info(fmt("link check: RTT %.2f ms, %d errors", lc.rtt_one_ms, lc.errors));
            });
        }
        float poll = static_cast<float>(app.board(rl).poll_interval.load() * 1000);
        ImGui::SetNextItemWidth(std::min(skin::px(140), ImGui::GetContentRegionAvail().x - skin::px(60)));
        if (ImGui::SliderFloat("poll ms", &poll, 50, 2000, "%.0f")) app.board(rl).poll_interval = std::max(0.05, poll / 1000.0);
        skin::EndGroupBox();
        // ---- C12
        if (!s.integrity.is_null()) {
            skin::BeginGroupBox("Integrity after reconnect (C12)");
            const auto& d = s.integrity["diffs"];
            if (d.size() == 0) {
                ImGui::TextUnformatted(fmt("%s: all RW registers as before.", s.integrity["block"].as_string().c_str()).c_str());
            } else {
                ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(p.accent_bad), "%s: %zu register(s) changed:",
                                   s.integrity["block"].as_string().c_str(), d.size());
                for (std::size_t i = 0; i < d.size(); ++i)
                    ImGui::TextUnformatted(fmt("  %s  was %Xh, now %Xh", d[i][0].as_string().c_str(), static_cast<unsigned>(d[i][1].as_int()),
                                               static_cast<unsigned>(d[i][2].as_int())).c_str());
            }
            skin::EndGroupBox();
        }
    }
};

}  // namespace

std::unique_ptr<Window> make_dashboard() { return std::make_unique<Dashboard>(); }

}  // namespace afeui::ui
