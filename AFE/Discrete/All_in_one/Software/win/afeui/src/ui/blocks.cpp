// blocks.cpp - the four block windows (3.3 TX, 3.4 RX, 3.5 PLL, 3.6 CDR) and the packet
// editor (T2).  Each draws from the snapshot; edits and functions are worker jobs.  When
// the block is not selected, its shadow values are shown greyed (C5).
#include <algorithm>
#include <cmath>

#include "afe/regmap.hpp"
#include "afe/rxdecode.hpp"
#include "afe/usb.hpp"
#include "implot.h"
#include "ui/windows.hpp"

namespace afeui::ui {

namespace {

std::string conv(const BlockView& v, const std::string& reg, const std::string& f, int prec = 1) {
    const auto& F = afe::regmap::field(afe::regmap::reg(v.rb, reg), f);
    if (!v.known(reg)) return "-";
    double x = v.field(reg, f) * F.scale + F.offset;
    return fmt("%.*f %s", prec, x, F.unit ? F.unit : "");
}

void section_gap() { ImGui::Dummy(ImVec2(0, skin::px(2))); }

class BlockWindow : public Window {
public:
    BlockWindow(const std::string& rl, const std::string& block) : Window(rl + ":" + block, rl), block_(block) {}
    std::string title() const override { return role + ": " + block_ + " Block"; }
    skin::Icon icon() const override {
        return block_ == "TX" ? skin::Icon::Tx : block_ == "RX" ? skin::Icon::Rx : block_ == "PLL" ? skin::Icon::Pll : skin::Icon::Cdr;
    }

protected:
    std::string block_;
};

// ====================================================================== TX (3.3)
class TxWindow : public BlockWindow {
public:
    explicit TxWindow(const std::string& rl) : BlockWindow(rl, "TX") {}
    ImVec2 default_size() const override { return ImVec2(skin::px(560), skin::px(600)); }
    void body(App& app) override {
        BlockView v(app, role, "TX");
        v.banner();
        const skin::Palette& p = skin::pal();
        // ---- T1 transmit
        skin::BeginGroupBox("Transmit (T1)");
        ImGui::TextUnformatted("Speed:");
        ImGui::SameLine(skin::px(70));
        v.radios("CTRL", "SPEED", {{"HS", "HS"}, {"FS", "FS"}, {"LS", "LS"}, {"FS_RATE", "FS rate"}});
        ImGui::TextUnformatted("Pattern:");
        ImGui::SameLine(skin::px(70));
        v.combo("##pattern", "PATTERN", "PATTERN", skin::px(150));
        double tick = afe::regmap::tx::T_TICK_NS;
        v.input_reg("LEN", "LEN", 0, 65535, skin::px(110));
        ImGui::SameLine();
        ImGui::TextUnformatted(fmt("bytes  (%.2f us)", v.reg("LEN") * tick / 1e3).c_str());
        v.input_reg("GAP", "GAP", 0, 65535, skin::px(110));
        ImGui::SameLine();
        ImGui::TextUnformatted(fmt("ticks = %.2f us", v.reg("GAP") * tick / 1e3).c_str());
        v.checks("CTRL", {"GO", "RPT"});
        std::string speed = afe::regmap::label(afe::regmap::field(afe::regmap::reg(v.rb, "CTRL"), "SPEED"), v.field("CTRL", "SPEED"));
        std::string pattern = afe::regmap::label(afe::regmap::field(afe::regmap::reg(v.rb, "PATTERN"), "PATTERN"), v.field("PATTERN", "PATTERN"));
        bool live = v.live();
        if (skin::Button("Single", ImVec2(0, 0), false, live))
            v.job("single " + pattern, [pattern, speed](BoardCtx& c) { c.s().driver_as<afe::TxDriver>("TX").start(pattern, speed, false); });
        ImGui::SameLine();
        if (skin::Button("Repeat", ImVec2(0, 0), true, live))
            v.job("repeat " + pattern, [pattern, speed](BoardCtx& c) { c.s().driver_as<afe::TxDriver>("TX").start(pattern, speed, true); });
        ImGui::SameLine();
        if (skin::Button("Stop", ImVec2(0, 0), false, live)) v.job("stop", [](BoardCtx& c) { c.s().driver_as<afe::TxDriver>("TX").stop(); });
        ImGui::SameLine();
        if (skin::Button("Packet editor (T2)...", ImVec2(0, 0), false, true)) app.open_packet_editor(role);
        skin::EndGroupBox();

        // ---- T7 presets
        skin::BeginGroupBox("Presets (T7)");
        static const std::pair<const char*, const char*> presets[] = {
            {"hs_test_j", "HS Test_J"}, {"hs_test_k", "HS Test_K"}, {"hs_test_packet", "HS Test_Packet"}, {"chirp_k", "Chirp K 1 ms"},
            {"fs_user", "FS user packet"}, {"ls_user", "LS user packet"}, {"se0_idle", "SE0 / idle"}, {"off", "All off"}};
        int n = 0;
        for (const auto& [pid0, label] : presets) {
            if (n % 4) ImGui::SameLine();
            if (skin::Button(label, ImVec2(skin::px(118), 0), false, live)) {
                std::string pid = pid0;
                v.job(std::string("preset ") + label, [pid](BoardCtx& c) { c.s().driver_as<afe::TxDriver>("TX").preset(pid); });
            }
            ++n;
        }
        skin::EndGroupBox();

        // ---- T3 amplitude, T4 timing
        skin::BeginGroupBox("Amplitude (T3) and timing (T4)");
        int amp = static_cast<int>(v.field("TRIM_TX", "TX_AMP"));
        ImGui::SetNextItemWidth(skin::px(200));
        ImGui::SliderInt("TX_AMP", &amp, 0, 15);
        if (ImGui::IsItemDeactivatedAfterEdit()) v.write_field("TRIM_TX", "TX_AMP", amp);
        int code = afe::TxDriver::amp_code(amp);
        ImGui::SameLine();
        ImGui::TextUnformatted(fmt("V_CTL %.1f mV, %.0f %% of nominal", code * 0.5, 100.0 * code / 1200.0).c_str());
        bool ovr = v.field("DAC", "OVR_EN") != 0;
        int dac = static_cast<int>(v.field("DAC", "DAC_CODE"));
        if (skin::Checkbox("DAC override", &ovr, live)) {
            int c0 = ovr ? std::clamp(dac ? dac : code, 960, 1410) : -1;
            v.job(ovr ? "DAC override on" : "DAC override off", [c0](BoardCtx& c) {
                c.s().driver_as<afe::TxDriver>("TX").dac_override(c0 < 0 ? std::nullopt : std::optional<int>(c0));
            });
        }
        ImGui::SameLine();
        skin::Checkbox("expert", &expert_);
        if (ImGui::IsItemEdited() && expert_) ImGui::OpenPopup("Expert mode");
        ImGui::SameLine();
        int lo = expert_ ? 0 : 960, hi = expert_ ? 4095 : 1410;
        if (input_int("code", &dac, 10, skin::px(110)) && ovr) {
            int c0 = std::clamp(dac, lo, hi);
            v.job("DAC code " + std::to_string(c0), [c0](BoardCtx& c) { c.s().driver_as<afe::TxDriver>("TX").dac_override(c0); });
        }
        ImGui::SameLine();
        ImGui::TextUnformatted(fmt("= %.1f mV", dac * 0.5).c_str());
        if (skin::BeginDialog("Expert mode", nullptr, skin::DlgIcon::Warn)) {
            ImGui::TextUnformatted("Expert mode lifts the DAC clamp (codes 960 - 1410).\nA code far above nominal stresses the TX "
                                   "and the device on the line (SR5).");
            if (skin::Button("OK", ImVec2(skin::px(80), 0), true)) ImGui::CloseCurrentPopup();
            ImGui::SameLine();
            if (skin::Button("Cancel", ImVec2(skin::px(80), 0))) {
                expert_ = false;
                ImGui::CloseCurrentPopup();
            }
            skin::EndDialog();
        }
        v.input("TX_LEAD", "TRIM_LEAD", "TX_LEAD", 0, 31, skin::px(110));
        ImGui::SameLine();
        ImGui::TextUnformatted(conv(v, "TRIM_LEAD", "TX_LEAD", 0).c_str());
        ImGui::SameLine(skin::px(280));
        v.input("TX_LAG", "TRIM_LEAD", "TX_LAG", 0, 7, skin::px(110));
        ImGui::SameLine();
        ImGui::TextUnformatted(conv(v, "TRIM_LEAD", "TX_LAG", 0).c_str());
        skin::EndGroupBox();

        // ---- T5 terminations
        skin::BeginGroupBox("Terminations (T5)");
        ImGui::BeginGroup();
        for (const auto& f : afe::regmap::reg(v.rb, "TERM").fields) {
            std::string nm(f.name);
            if (nm.rfind("RSVD", 0) == 0) continue;
            std::string label = nm == "FS_SUSPND" ? nm + " (no effect)" : nm;
            v.check(label.c_str(), "TERM", nm);
        }
        ImGui::EndGroup();
        ImGui::SameLine(skin::px(220));
        line_diagram(v.field("TERM", "DP_PULLUP_EN") != 0, v.field("TERM", "HS_TERM_EN") != 0, v.field("TERM", "PD_EN0") != 0,
                     v.field("TERM", "PD_EN1") != 0, skin::px(280), skin::px(110));
        skin::EndGroupBox();
        v.end();

        // ---- T6 line monitor (shown also when not live: the last values)
        skin::BeginGroupBox("Line monitor (T6)");
        std::string ls = "-";
        if (v.known("STATUS")) {
            bool dp = v.field("STATUS", "RXDP"), dm = v.field("STATUS", "RXDM");
            bool j = v.field("CTRL", "SPEED") == 2 ? dm : dp;
            ls = dp && dm ? "SE1" : !dp && !dm ? "SE0" : j ? "J" : "K";
        }
        v.lamp("RXDP", "STATUS", "RXDP");
        ImGui::SameLine(0, skin::px(12));
        v.lamp("RXDM", "STATUS", "RXDM");
        ImGui::SameLine(0, skin::px(12));
        v.lamp("RXRCV", "STATUS", "RXRCV");
        ImGui::SameLine(0, skin::px(12));
        ImGui::TextUnformatted(("line " + ls).c_str());
        v.lamp("TX active", "STATUS", "TX_ACTIVE", p.accent_bad);
        ImGui::SameLine(0, skin::px(12));
        v.lamp("VBUS", "STATUS", "VBUS_DET");
        ImGui::SameLine(0, skin::px(12));
        v.lamp("MMCM", "STATUS", "MMCM_LOCKED");
        ImGui::SameLine(0, skin::px(12));
        v.lamp("DAC busy", "STATUS", "DAC_BUSY", p.accent_warn);
        std::uint32_t pc = v.reg("PKT_CNT");
        double r = v.live() ? rate(role + ":TX.PKT_CNT", pc, v.s.t_now, 0xFF) : 0;
        ImGui::TextUnformatted(fmt("PKT_CNT %u   %.0f packets/s", pc, r).c_str());
        skin::EndGroupBox();
        section_gap();
        function_buttons(app, role, {"tx_amp_steps", "tx_dac"});
        if (skin::Button("TX bring-up (T9)...", ImVec2(0, 0), false, v.s.connected())) app.run_procedure(role, "tx_bringup");
    }

private:
    bool expert_ = false;
};

// ====================================================================== RX (3.4)
class RxWindow : public BlockWindow {
public:
    explicit RxWindow(const std::string& rl) : BlockWindow(rl, "RX") {}
    ImVec2 default_size() const override { return ImVec2(skin::px(540), skin::px(560)); }
    void body(App& app) override {
        BlockView v(app, role, "RX");
        v.banner();
        skin::BeginGroupBox("Control (X1)");
        v.checks("CTRL");
        ImGui::TextDisabled("HS termination of this board: TX window, TERM.HS_TERM_EN.");
        skin::EndGroupBox();
        // ---- X2 thresholds
        skin::BeginGroupBox("Thresholds (X2)");
        double sqr = 0.093, dcr = 0.475;
        if (const auto* c = v.s.cal.find("rx.sq_ratio"); c && c->is_number()) sqr = c->as_double();
        if (const auto* c = v.s.cal.find("rx.dc_ratio"); c && c->is_number()) dcr = c->as_double();
        v.input("V_SQ mV", "DAC_SQ", "V_SQ", 0, 4095, skin::px(120), 10);
        ImGui::SameLine();
        ImGui::TextUnformatted(fmt("trip about %.1f mV (x %.3f)", v.field("DAC_SQ", "V_SQ") * sqr, sqr).c_str());
        v.input("V_DISC mV", "DAC_DC", "V_DISC", 0, 4095, skin::px(120), 10);
        ImGui::SameLine();
        ImGui::TextUnformatted(fmt("trip about %.1f mV (x %.3f)", v.field("DAC_DC", "V_DISC") * dcr, dcr).c_str());
        skin::EndGroupBox();
        // ---- X3 taps
        skin::BeginGroupBox("IDELAY taps (X3)");
        const double tap = afe::rxdecode::TAP_PS;
        v.input("TAP_M", "TAP_M", "TAP_M", 0, 31, skin::px(110));
        ImGui::SameLine();
        ImGui::TextUnformatted(fmt("%.0f ps", v.reg("TAP_M") * tap).c_str());
        ImGui::SameLine(skin::px(270));
        v.input("TAP_S", "TAP_S", "TAP_S", 0, 31, skin::px(110));
        ImGui::SameLine();
        ImGui::TextUnformatted(fmt("%.0f ps", v.reg("TAP_S") * tap).c_str());
        ImGui::TextUnformatted(fmt("slave - master = %+.0f ps",
                                   (static_cast<double>(v.reg("TAP_S")) - static_cast<double>(v.reg("TAP_M"))) * tap).c_str());
        skin::EndGroupBox();
        v.end();
        // ---- status, X8 counters
        skin::BeginGroupBox("Status and counters (X8)");
        const skin::Palette& p = skin::pal();
        v.lamp("MMCM", "STATUS", "MMCM_LOCKED");
        ImGui::SameLine(0, skin::px(10));
        v.lamp("IDELAY", "STATUS", "IDELAY_RDY");
        ImGui::SameLine(0, skin::px(10));
        v.lamp("armed", "STATUS", "ARMED", p.accent_warn);
        ImGui::SameLine(0, skin::px(10));
        v.lamp("done", "STATUS", "DONE");
        v.lamp("VBUS", "STATUS", "VBUS_DET");
        ImGui::SameLine(0, skin::px(10));
        v.lamp("SQUELCH_A", "STATUS", "SQUELCH_A", p.accent_warn);
        ImGui::SameLine(0, skin::px(10));
        v.lamp("DISC_A", "STATUS", "DISC_A", p.accent_bad);
        std::uint32_t sq = v.reg("SQ_CNT"), dc = v.reg("DC_CNT");
        double rs = v.live() ? rate(role + ":RX.SQ_CNT", sq, v.s.t_now, 0xFFFF) : 0;
        double rd = v.live() ? rate(role + ":RX.DC_CNT", dc, v.s.t_now, 0xFFFF) : 0;
        ImGui::TextUnformatted(fmt("SQ_CNT %5u  %8.0f /s", sq, rs).c_str());
        ImGui::TextUnformatted(fmt("DC_CNT %5u  %8.0f /s", dc, rd).c_str());
        skin::EndGroupBox();
        // ---- X4 capture
        skin::BeginGroupBox("Capture (X4 - X7, X12)");
        static const char* trigs[] = {"SQUELCH_FALL", "IMMEDIATE", "DISC_RISE", "SQUELCH_RISE"};
        const auto& F = afe::regmap::field(afe::regmap::reg(v.rb, "TRIG"), "SRC");
        std::vector<std::string> names;
        for (const auto& e : F.enums) names.emplace_back(e.name);
        if (names.empty()) names.assign(std::begin(trigs), std::end(trigs));
        if (trig_.empty())
            trig_ = std::find(names.begin(), names.end(), "SQUELCH_FALL") != names.end() ? "SQUELCH_FALL" : names.front();
        ImGui::SetNextItemWidth(skin::px(150));
        if (ImGui::BeginCombo("trigger", trig_.c_str())) {
            for (const auto& nm : names)
                if (skin::Selectable(nm.c_str(), nm == trig_)) trig_ = nm;
            ImGui::EndCombo();
        }
        ImGui::SameLine();
        ImGui::SetNextItemWidth(skin::px(100));
        ImGui::InputInt("pre-trigger", &pre_, 16, 256);
        pre_ = std::clamp(pre_, 0, 8191);
        ImGui::SameLine();
        skin::Checkbox("FS/LS", &fsls_);
        bool con = v.s.connected();
        if (skin::Button("Capture + decode", ImVec2(0, 0), true, con)) {
            afe::Json a = afe::Json::object();
            a["trig"] = trig_;
            a["pre"] = pre_;
            if (fsls_) a["speed"] = "FS";
            app.run_function(role, "rx_capture_decode", a, "X4 capture");
        }
        ImGui::SameLine();
        if (skin::Button("Open capture file...", ImVec2(0, 0), false, true)) {
            std::string r = role;
            App* ap = &app;
            app.ask_path("Open capture", app.capture_dir() + "/", [ap, r](const std::string& path) {
                try {
                    auto [words, meta] = afe::rxdecode::load(path);
                    afe::Json m = afe::Json::object();
                    for (const auto& [k, val] : meta) m[k] = val;
                    ap->open_capture(r, words, m, path);
                } catch (const std::exception& e) {
                    ap->message("Open capture", e.what(), skin::DlgIcon::Warn);
                }
            });
        }
        skin::EndGroupBox();
        section_gap();
        function_buttons(app, role, {"rx_counter_rates", "squelch_sweep", "disc_sweep", "rx_tap_sweep"});
        if (skin::Button("RX bring-up (X11)...", ImVec2(0, 0), false, con)) app.run_procedure(role, "rx_bringup");
    }

private:
    std::string trig_;
    int pre_ = 64;
    bool fsls_ = false;
};

// ====================================================================== PLL (3.5)
class PllWindow : public BlockWindow {
public:
    explicit PllWindow(const std::string& rl) : BlockWindow(rl, "PLL") {}
    ImVec2 default_size() const override { return ImVec2(skin::px(560), skin::px(620)); }
    void body(App& app) override {
        BlockView v(app, role, "PLL");
        v.banner();
        skin::BeginGroupBox("Control (P1)");
        v.checks("CTRL", {"LOL_CLR"});
        ImGui::SameLine(0, skin::px(12));
        v.pulse("LOL_CLR", "CTRL", "LOL_CLR");
        ImGui::TextUnformatted("Reference:");
        ImGui::SameLine(skin::px(90));
        v.combo("##refsrc", "CTRL", "REFSRC", skin::px(150));
        ImGui::SameLine();
        ImGui::SetNextItemWidth(skin::px(120));
        ImGui::InputDouble("ext MHz", &ext_mhz_, 0, 0, "%.4f");
        skin::EndGroupBox();
        skin::BeginGroupBox("Dividers (P2) and open loop (P3)");
        ImGui::TextUnformatted("REFSEL:");
        ImGui::SameLine(skin::px(90));
        v.combo("##refsel", "REFSEL", "REFSEL", skin::px(150));
        ImGui::SameLine();
        v.check("REAL26", "REFSEL", "REAL26");
        ImGui::TextUnformatted("MUXSEL:");
        ImGui::SameLine(skin::px(90));
        v.combo("##muxsel", "MUXSEL", "MUXSEL", skin::px(150));
        divider_table(v);
        skin::Checkbox("expert dividers", &expert_);
        if (expert_) {
            v.input_reg("R", "R_DIV", 1, 16383, skin::px(110));
            ImGui::SameLine();
            v.input_reg("N", "N_DIV", 1, 8191, skin::px(110));
            ImGui::SameLine();
            v.input_reg("CPI", "CPI", 0, 7, skin::px(90));
            ImGui::SameLine();
            if (skin::Button("PROG", ImVec2(0, 0), false, v.live()))
                v.job("PROG", [](BoardCtx& c) { c.s().driver("PLL").write("PROG", 1); });
            // the ADF4002 counts the VCO through the CDCM1804's /2: N_eff = 2 N
            double fref = fref_hz(v);
            if (v.known("R_DIV") && v.known("N_DIV") && v.reg("R_DIV") > 0) {
                std::uint32_t n = v.reg("N_DIV");
                double fpfd = fref / v.reg("R_DIV");
                ImGui::TextUnformatted(fmt("f_PFD %.4f MHz, N_eff %u, f_vco = 2 N f_PFD = %.3f MHz", fpfd / 1e6, 2 * n,
                                           2.0 * n * fpfd / 1e6).c_str());
            }
            if (v.known("CPI")) ImGui::TextUnformatted(fmt("ICP = 0.625 mA x (CPI + 1) = %.3f mA", 0.625 * (v.field("CPI", "CPI") + 1)).c_str());
        }
        v.input("VTUNE_SET mV", "DAC", "VTUNE_SET", 0, 4095, skin::px(120), 10);
        skin::EndGroupBox();
        v.end();
        // ---- P4 live view
        skin::BeginGroupBox("Live (P4)");
        const skin::Palette& p = skin::pal();
        const char* lamps[][2] = {{"MMCM", "MMCM_LOCKED"}, {"lock", "PLL_LOCK"}, {"lol", "LOL"}, {"refsel_err", "REFSEL_ERR"},
                                  {"MUXOUT", "MUXOUT"},    {"busy", "ADF_BUSY"}, {"ph_valid", "PH_VALID"}, {"alive", "CLK_ALIVE"}};
        int i = 0;
        for (auto& l : lamps) {
            if (i % 4) ImGui::SameLine(0, skin::px(10));
            bool bad = std::string(l[1]) == "LOL" || std::string(l[1]) == "REFSEL_ERR";
            v.lamp(l[0], "STATUS", l[1], bad ? p.accent_bad : p.accent_ok);
            ++i;
        }
        double fref = fref_hz(v);
        double fbit = 8.0 * v.reg("FCNT") * fref / 16384.0;
        double vt = v.field("ADC", "VTUNE") * afe::ADC_V;
        ImGui::TextUnformatted(fmt("f_bit %.4f MHz (%+.1f ppm)   VTUNE %.3f V", fbit / 1e6, fbit ? (fbit / 480e6 - 1) * 1e6 : 0.0, vt).c_str());
        ImGui::TextUnformatted(fmt("T_LOCK %u us   T_DLD %u us   PHASE %u%s   PH_ERR %u   FB_DIV %u", v.reg("T_LOCK"), v.reg("T_DLD"),
                                   v.field("PHASE", "PHASE"), v.field("PHASE", "VALID") ? "" : " (invalid)", v.reg("PH_ERR"),
                                   v.reg("FB_DIV")).c_str());
        if (v.live()) {
            history(role + ":PLL.fbit", v.s.t_now, fbit / 1e6);
            history(role + ":PLL.vtune", v.s.t_now, vt);
        }
        const auto* hf = history_of(role + ":PLL.fbit");
        const auto* hv = history_of(role + ":PLL.vtune");
        if (ImPlot::BeginPlot("##pllstrip", ImVec2(-1, skin::px(150)), ImPlotFlags_NoMenus)) {
            ImPlot::SetupAxes("t (s)", "f_bit (MHz)", ImPlotAxisFlags_AutoFit, ImPlotAxisFlags_AutoFit);
            ImPlot::SetupAxis(ImAxis_Y2, "VTUNE (V)", ImPlotAxisFlags_AuxDefault | ImPlotAxisFlags_AutoFit);
            if (hf && !hf->empty()) {
                ImPlot::SetAxes(ImAxis_X1, ImAxis_Y1);
                ImPlotSpec sp = plot_spec();
                sp.Stride = static_cast<int>(sizeof((*hf)[0]));
                ImPlot::PlotLine("f_bit", &(*hf)[0].first, &(*hf)[0].second, static_cast<int>(hf->size()), sp);
            }
            if (hv && !hv->empty()) {
                ImPlot::SetAxes(ImAxis_X1, ImAxis_Y2);
                ImPlotSpec sp = plot_spec();
                sp.Stride = static_cast<int>(sizeof((*hv)[0]));
                ImPlot::PlotLine("VTUNE", &(*hv)[0].first, &(*hv)[0].second, static_cast<int>(hv->size()), sp);
            }
            ImPlot::EndPlot();
        }
        skin::EndGroupBox();
        section_gap();
        function_buttons(app, role, {"pll_vco_curve", "pll_lock_stats", "pll_reference_cases", "pll_phase_stats", "pll_stability"});
        if (skin::Button("PLL bring-up (P10)...", ImVec2(0, 0), false, v.s.connected())) app.run_procedure(role, "pll_bringup");
    }

private:
    double fref_hz(const BlockView& v) const {
        std::uint32_t src = v.field("CTRL", "REFSRC");
        return src == 0 ? 24e6 : src == 1 ? 19.2e6 : ext_mhz_ * 1e6;
    }
    double ext_mhz_ = 26.0;

    // P2: R / N / CPI the FPGA loads per REFSEL (pll_board.md 4.2), the row in use marked
    static void divider_table(BlockView& v) {
        struct Row {
            int refsel;
            bool real26;
            const char *sel, *fref;
            int r, n, cpi;
            const char *fpfd, *note;
        };
        static const Row rows[] = {
            {1, false, "01", "24 MHz", 1, 10, 1, "24 MHz", "nominal"},
            {0, false, "00", "19.2 MHz", 2, 25, 4, "9.6 MHz", "loop gain as 01"},
            {2, false, "10", "26 MHz", 1, 10, 1, "26 MHz", "520 MHz, no lock"},
            {2, true, "10+REAL26", "26 MHz", 13, 120, 7, "2 MHz", "480 MHz, narrow"},
            {3, false, "11", "24 MHz", 1, 10, 1, "24 MHz", "refsel_err"},
        };
        bool known = v.known("REFSEL");
        int sel = static_cast<int>(v.field("REFSEL", "REFSEL"));
        bool r26 = v.field("REFSEL", "REAL26") != 0;
        if (!ImGui::BeginTable("##div", 8, ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_NoHostExtendX))
            return;
        for (const char* h : {"REFSEL", "f_ref", "R", "N", "f_PFD", "N_eff", "ICP", "note"}) ImGui::TableSetupColumn(h);
        ImGui::TableHeadersRow();
        for (const auto& row : rows) {
            ImGui::TableNextRow();
            // REAL26 only changes REFSEL 10
            bool on = known && sel == row.refsel && (row.refsel != 2 || r26 == row.real26);
            if (on) {
                ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0, skin::pal().highlight);
                ImGui::PushStyleColor(ImGuiCol_Text, skin::pal().highlight_text);
            }
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(row.sel);
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(row.fref);
            ImGui::TableNextColumn();
            ImGui::Text("%d", row.r);
            ImGui::TableNextColumn();
            ImGui::Text("%d", row.n);
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(row.fpfd);
            ImGui::TableNextColumn();
            ImGui::Text("%d", 2 * row.n);
            ImGui::TableNextColumn();
            ImGui::Text("%.3f mA", 0.625 * (row.cpi + 1));
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(row.note);
            if (on) ImGui::PopStyleColor();
        }
        ImGui::EndTable();
    }
    bool expert_ = false;
};

// ====================================================================== CDR (3.6)
class CdrWindow : public BlockWindow {
public:
    explicit CdrWindow(const std::string& rl) : BlockWindow(rl, "CDR") {}
    ImVec2 default_size() const override { return ImVec2(skin::px(560), skin::px(600)); }
    void body(App& app) override {
        BlockView v(app, role, "CDR");
        v.banner();
        bool live = v.live();
        skin::BeginGroupBox("Control (D1)");
        v.check("CDR_EN", "CTRL", "CDR_EN");
        ImGui::SameLine(0, skin::px(12));
        v.check("FF_SET", "CTRL", "FF_SET");
        ImGui::SameLine(0, skin::px(12));
        v.check("VCO_OFF", "CTRL", "VCO_OFF");
        ImGui::SameLine(0, skin::px(12));
        v.pulse("CLR", "CTRL", "CLR");
        ImGui::TextUnformatted("Data:");
        ImGui::SameLine(skin::px(70));
        int ds = v.field("CTRL", "DSRC_RX") ? 2 : v.field("CTRL", "DSRC_FPGA") ? 1 : 0;
        const char* dsn[] = {"SMA", "FPGA", "RX loop"};
        const char* dsk[] = {"sma", "fpga", "rx"};
        for (int k = 0; k < 3; ++k) {
            if (k) ImGui::SameLine(0, skin::px(10));
            if (skin::Radio(dsn[k], ds == k, live) && ds != k) {
                std::string src = dsk[k];
                v.job("data source " + src, [src](BoardCtx& c) { c.s().driver_as<afe::CdrDriver>("CDR").set_data_source(src); });
            }
        }
        ImGui::TextUnformatted("Coarse:");
        ImGui::SameLine(skin::px(70));
        v.radios("CTRL", "CSRC");
        skin::EndGroupBox();
        skin::BeginGroupBox("Pattern generator (D2) and tuning (D3)");
        ImGui::TextUnformatted("Mode:");
        ImGui::SameLine(skin::px(70));
        v.radios("TXMODE", "TXMODE");
        v.input("TXLEN", "TXLEN", "TXLEN", 0, 255, skin::px(110));
        ImGui::SameLine();
        ImGui::TextUnformatted("bytes");
        ImGui::SameLine(skin::px(270));
        v.input("TXGAP", "TXGAP", "TXGAP", 0, 255, skin::px(110));
        ImGui::SameLine();
        ImGui::TextUnformatted(conv(v, "TXGAP", "TXGAP", 0).c_str());
        v.input("V_A mV", "DACA", "V_A", 0, 4095, skin::px(120), 10);
        ImGui::SameLine(skin::px(270));
        v.input("Coarse mV", "DACB", "V_COARSE", 0, 4095, skin::px(120), 10);
        v.input("IDLY", "IDLY", "IDLY", 0, 31, skin::px(110));
        ImGui::SameLine();
        ImGui::TextUnformatted(fmt("= %.0f ps", v.reg("IDLY") * afe::regmap::cdr::T_IDELAY_TAP_PS).c_str());
        skin::EndGroupBox();
        v.end();
        // ---- D4 live
        skin::BeginGroupBox("Live (D4)");
        const char* lamps[][2] = {{"MMCM", "MMCM_LOCKED"}, {"RX alive", "RX_ALIVE"}, {"IDELAY", "IDELAY_RDY"},
                                  {"PRBS sync", "PRBS_SYNC"}, {"TX busy", "TX_BUSY"},  {"snapshot", "SNAP_OK"}};
        for (int i = 0; i < 6; ++i) {
            if (i % 3) ImGui::SameLine(0, skin::px(10));
            v.lamp(lamps[i][0], "STATUS", lamps[i][1]);
        }
        double f = 8.0 * v.reg("FCNT") * afe::F_SYS / static_cast<double>(1 << 20);
        ImGui::TextUnformatted(fmt("CLK_RX %.4f MHz (%+.0f ppm)   CDR_CH_OUT %.3f V", f / 1e6, f ? (f / 480e6 - 1) * 1e6 : 0.0,
                                   v.field("ADC", "CDR_CH_OUT") * afe::ADC_V).c_str());
        double rx = v.reg("RXPKT");
        ImGui::TextUnformatted(fmt("TXPKT %u   RXPKT %u   RXOK %u", v.reg("TXPKT"), v.reg("RXPKT"), v.reg("RXOK")).c_str());
        ImGui::TextUnformatted(fmt("SYNC bits lost: mean %.1f  max %u  min %u", rx ? v.reg("LOSTS") / rx : 0.0, v.reg("LOSTMAX"),
                                   v.reg("LOSTMIN")).c_str());
        afe::Ber b = afe::CdrDriver::ber(v.reg("PBITS"), v.reg("PERR"));
        std::string bt = b.ber ? fmt("BER %.2e (95 %% < %.2e)", *b.ber, b.upper95.value_or(0)) :
                                 (b.upper95 ? fmt("BER < %.2e (95 %%)", *b.upper95) : std::string("BER -"));
        ImGui::TextUnformatted(fmt("PBITS %u  PERR %u   %s", v.reg("PBITS"), v.reg("PERR"), bt.c_str()).c_str());
        skin::EndGroupBox();
        section_gap();
        function_buttons(app, role, {"cdr_freq_cal", "cdr_tuning_curve", "cdr_packet_test", "cdr_ber", "cdr_bathtub", "cdr_ext_data"});
        if (skin::Button("CDR bring-up (D11)...", ImVec2(0, 0), false, v.s.connected())) app.run_procedure(role, "cdr_bringup");
    }
};

// ====================================================================== T2 packet editor
class PacketEditor : public Window {
public:
    explicit PacketEditor(const std::string& rl) : Window(rl + ":packet", rl) {}
    std::string title() const override { return role + ": Packet Editor"; }
    skin::Icon icon() const override { return skin::Icon::Tx; }
    ImVec2 default_size() const override { return ImVec2(skin::px(500), skin::px(380)); }
    void body(App& app) override {
        static const char* pids[] = {"OUT", "IN", "SOF", "SETUP", "DATA0", "DATA1", "DATA2", "MDATA", "ACK", "NAK", "STALL", "NYET"};
        ImGui::SetNextItemWidth(skin::px(120));
        if (ImGui::BeginCombo("PID", pid_.c_str())) {
            for (const char* p : pids)
                if (skin::Selectable(p, pid_ == p)) pid_ = p;
            ImGui::EndCombo();
        }
        afe::usb::Bytes pkt;
        std::string err;
        try {
            if (pid_ == "OUT" || pid_ == "IN" || pid_ == "SETUP") {
                ImGui::SetNextItemWidth(skin::px(100));
                ImGui::InputInt("address", &addr_);
                ImGui::SameLine();
                ImGui::SetNextItemWidth(skin::px(100));
                ImGui::InputInt("endpoint", &endp_);
                addr_ = std::clamp(addr_, 0, 127);
                endp_ = std::clamp(endp_, 0, 15);
                pkt = afe::usb::token(pid_, addr_, endp_);
            } else if (pid_ == "SOF") {
                ImGui::SetNextItemWidth(skin::px(120));
                ImGui::InputInt("frame", &frame_);
                frame_ = std::clamp(frame_, 0, 2047);
                pkt = afe::usb::sof(frame_);
            } else if (pid_.rfind("DATA", 0) == 0 || pid_ == "MDATA") {
                ImGui::TextUnformatted("Payload (hex bytes):");
                ImGui::SetNextItemWidth(-1);
                ImGui::InputTextMultiline("##payload", data_, sizeof data_, ImVec2(-1, skin::px(70)));
                pkt = afe::usb::data(pid_, afe::from_hex(strip(data_)));
            } else {
                pkt = afe::usb::handshake(pid_);
            }
        } catch (const std::exception& e) {
            err = e.what();
        }
        ImGui::Separator();
        if (!err.empty()) {
            ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(skin::pal().accent_bad), "%s", err.c_str());
        } else {
            ImGui::TextUnformatted(fmt("%zu bytes, CRC added automatically:", pkt.size()).c_str());
            ImGui::PushFont(skin::fonts().mono);
            std::string h;
            for (std::size_t i = 0; i < pkt.size(); ++i) h += hex(pkt[i], 2) + ((i % 16) == 15 ? "\n" : " ");
            ImGui::TextWrapped("%s", h.c_str());
            ImGui::PopFont();
            ImGui::TextUnformatted(("check: " + afe::usb::check(pkt)).c_str());
            if (pkt.size() > 64) ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(skin::pal().accent_bad), "longer than the 64-byte buffer");
        }
        ImGui::Separator();
        ImGui::TextUnformatted("Send at");
        ImGui::SameLine();
        for (const char* sp : {"HS", "FS", "LS"}) {
            if (skin::Radio(sp, speed_ == sp)) speed_ = sp;
            ImGui::SameLine();
        }
        skin::Checkbox("repeat", &rpt_);
        bool ok = err.empty() && pkt.size() <= 64 && app.snapshot(role).connected();
        if (skin::Button("Load buffer", ImVec2(0, 0), false, ok)) {
            app.board(role).post("TX: load user buffer", [pkt](BoardCtx& c) { c.s().tx().load_buffer(pkt); });
        }
        ImGui::SameLine();
        if (skin::Button("Load and send", ImVec2(0, 0), true, ok)) {
            std::string sp = speed_;
            bool r = rpt_;
            app.board(role).post("TX: send user packet", [pkt, sp, r](BoardCtx& c) {
                auto& tx = c.s().tx();
                tx.load_buffer(pkt);
                tx.start("USER", sp, r, static_cast<std::uint32_t>(pkt.size()));
            });
        }
    }

private:
    static std::string strip(const char* s) {
        std::string o;
        for (; *s; ++s)
            if (std::isxdigit(static_cast<unsigned char>(*s))) o += *s;
        if (o.size() % 2) o.pop_back();
        return o;
    }
    std::string pid_ = "DATA0", speed_ = "FS";
    int addr_ = 0, endp_ = 0, frame_ = 0;
    bool rpt_ = true;
    char data_[1024] = "80 06 00 01 00 00 40 00";
};

}  // namespace

std::unique_ptr<Window> make_block_window(const std::string& role, const std::string& block) {
    if (block == "TX") return std::make_unique<TxWindow>(role);
    if (block == "RX") return std::make_unique<RxWindow>(role);
    if (block == "PLL") return std::make_unique<PllWindow>(role);
    return std::make_unique<CdrWindow>(role);
}

std::unique_ptr<Window> make_packet_editor(const std::string& role) { return std::make_unique<PacketEditor>(role); }

}  // namespace afeui::ui
