// emu_capture.cpp - synthetic RX capture buffer (capture.py) and the [M] truth table (truth.py)
#include <algorithm>
#include <cmath>

#include "afe/emulator.hpp"
#include "afe/usb.hpp"

namespace afe::emu {

namespace {
constexpr double T_WORD = 8 / 0.96;   // ns per capture word
constexpr double T_S = 1 / 0.96;      // ns per master / slave sample
constexpr double TAP_NS = 0.078125;
constexpr double T_ON = 11.0, T_OFF = 20.0, T_DISC = 4.0;

using Edge = std::pair<double, int>;

std::vector<Edge> packet_edges(const std::vector<int>& bits, double t0, double ui, double jitter, PyRandom& rng) {
    std::vector<Edge> out;
    int level = 1;
    if (!bits.empty() && std::all_of(bits.begin(), bits.end(), [&](int b) { return b == bits[0]; })) {
        if (bits[0] != 1) out = {{t0, bits[0]}, {t0 + static_cast<double>(bits.size()) * ui, 1}};
        return out;
    }
    for (std::size_t i = 0; i < bits.size(); ++i) {
        if (bits[i] != level) {
            out.emplace_back(t0 + static_cast<double>(i) * ui + rng.gauss(0.0, jitter), bits[i]);
            level = bits[i];
        }
    }
    if (level != 1) out.emplace_back(t0 + static_cast<double>(bits.size()) * ui + rng.gauss(0.0, jitter), 1);
    return out;
}
}  // namespace

std::vector<std::uint32_t> build_capture(AioBoard& board, RegFile& rx_regs, std::uint32_t trig_src, std::size_t n_words,
                                         std::uint64_t seed, AioBoard* talker, bool talker_given) {
    const BoardParams& p = board.p;
    PyRandom rng(seed);
    if (!talker_given) talker = board.line->recent_talker(board.now());
    TxModel* tx = talker ? &talker->tx : nullptr;
    double pre = rx_regs.get("PRE");
    double tap_m = rx_regs.get("TAP_M"), tap_s = rx_regs.get("TAP_S");
    double total_ns = static_cast<double>(n_words) * T_WORD;
    double amp = board.line->amplitude_mv(&board, talker);
    const Cable* cable = (tx && &tx->board != &board && board.line->cable) ? &*board.line->cable : nullptr;
    double ppm = (!tx || &tx->board == &board) ? p.rx_ppm : tx->board.p.clk_ppm - p.clk_ppm;
    double jitter = std::pow(std::pow(p.rx_jitter_ps, 2.0) + (cable ? std::pow(cable->jitter_ps, 2.0) : 0.0), 0.5) * 1e-3;
    double sq_trip = p.sq_ratio * rx_regs.get("DAC_SQ");
    double dc_trip = p.dc_ratio * rx_regs.get("DAC_DC");
    std::vector<Edge> edges;
    std::vector<std::pair<double, double>> sq_low, dc_high;
    if (tx && amp > 0) {
        std::uint32_t speed = tx->speed();
        static constexpr double RATE[4] = {480.0, 12.0, 1.5, 12.0};
        double ui = 1e3 / RATE[speed] * (1 - ppm * 1e-6);
        std::uint32_t pat = tx->regs->f("PATTERN", "PATTERN");
        auto pkt = usb::tx_packet(static_cast<int>(pat), static_cast<int>(tx->regs->get("LEN")),
                                  usb::Bytes(tx->buf.begin(), tx->buf.end()));
        bool sync = !tx->regs->f("CTRL", "SYNC_DIS");
        std::vector<int> bits;
        if (pkt) {
            bits = usb::line_bits(*pkt, speed == 0, sync);
            if (speed != 0) bits.insert(bits.end(), {0, 0});   // SE0 EOP, seen as K
        } else {
            int lvl = pat == 2 ? 1 : 0;
            bits.assign(static_cast<std::size_t>(std::max(8L, py_int_round(tx->packet_time() * 1e9 / ui))), lvl);
        }
        double dur = static_cast<double>(bits.size()) * ui;
        double cycle = tx->regs->f("CTRL", "RPT") ? tx->cycle_time() * 1e9 * (1 - ppm * 1e-6) : 1e12;
        double t_trig = pre * T_WORD;
        double first;
        if (trig_src == 0) {
            first = t_trig - 0.37 * std::min(cycle, total_ns);
        } else {
            std::size_t i0 = 0;
            auto it = std::find(bits.begin(), bits.end(), 0);
            if (it != bits.end()) i0 = static_cast<std::size_t>(it - bits.begin());
            double first_edge_off = static_cast<double>(i0) * ui;
            double off = trig_src == 1 ? T_ON : trig_src == 2 ? T_DISC : 0.0;
            first = t_trig - off - first_edge_off;
        }
        long k = cycle < 1e11 ? -static_cast<long>(py_floordiv(first, cycle)) - 1 : 0;
        while (true) {
            double t0 = first + static_cast<double>(k) * cycle;
            if (t0 > total_ns) break;
            if (t0 + dur + T_OFF > 0) {
                auto es = packet_edges(bits, t0, ui, jitter, rng);
                edges.insert(edges.end(), es.begin(), es.end());
                double t_first = !es.empty() ? es[0].first : t0;
                double t_end = t0 + dur;
                if (amp > sq_trip) sq_low.emplace_back(t_first + T_ON, t_end + T_OFF);
                if (amp > dc_trip) dc_high.emplace_back(t_first + T_DISC, t_end + T_DISC);
            }
            ++k;
            if (cycle >= 1e11) break;
        }
    }
    std::sort(edges.begin(), edges.end());
    std::vector<double> et;
    std::vector<int> ev;
    et.reserve(edges.size());
    ev.reserve(edges.size());
    for (const auto& e : edges) {
        et.push_back(e.first);
        ev.push_back(e.second);
    }
    auto level = [&](double tt) {
        auto i = std::upper_bound(et.begin(), et.end(), tt) - et.begin() - 1;   // bisect_right - 1
        return i >= 0 ? ev[static_cast<std::size_t>(i)] : 1;
    };
    const std::size_t n = n_words * 8;
    auto paint = [&](const std::vector<std::pair<double, double>>& wins, int inside) {
        std::vector<std::uint8_t> arr(n, static_cast<std::uint8_t>(1 - inside));
        for (const auto& [a, b] : wins) {
            long i0 = std::max(0L, static_cast<long>(a / T_S) + 1);
            long i1 = std::min(static_cast<long>(n), static_cast<long>(b / T_S) + 1);
            if (i1 > i0) std::fill(arr.begin() + i0, arr.begin() + i1, static_cast<std::uint8_t>(inside));
        }
        return arr;
    };
    auto sqa = paint(sq_low, 0);   // SQUELCH_A = 1 when idle
    auto dca = paint(dc_high, 1);
    std::vector<std::uint32_t> words;
    words.reserve(n_words);
    double dm = tap_m * TAP_NS, ds = tap_s * TAP_NS + p.rx_skew_ps * 1e-3;
    for (std::size_t w = 0; w < n_words; ++w) {
        std::uint32_t m = 0, s = 0, sq = 0, dc = 0;
        for (int i = 0; i < 8; ++i) {
            std::size_t j = w * 8 + static_cast<std::size_t>(i);
            double tc = static_cast<double>(j) * T_S;
            if (level(tc - ds)) s |= 1u << i;   // slave: the more delayed path, older value
            if (level(tc - dm)) m |= 1u << i;
            sq |= static_cast<std::uint32_t>(sqa[j]) << i;
            dc |= static_cast<std::uint32_t>(dca[j]) << i;
        }
        words.push_back(m | (s << 8) | (sq << 16) | (dc << 24));
    }
    return words;
}

// ====================================================================== truth
Truth default_truth(AioBoard& board) {
    AioBoard* b = &board;
    auto c = [](double v) { return [v] { return v; }; };
    return Truth{
        {"line.hs_amplitude", [b] { return b->line->hs_amplitude_mv(b); }},
        {"line.amplitude", [b] { return b->line->amplitude_mv(b); }},
        {"tx.amplitude", [b] { return b->line->hs_amplitude_mv(b); }},
        {"tx.v_ctl", [b] { return b->tx.dac_code * 0.5; }},
        {"tx.bias.v_rs", c(284.0)},
        {"usb.hs.vhsoh", [b] { return b->line->hs_amplitude_mv(b); }},
        {"usb.hs.vhsol", c(0.0)},
        {"tx.hs.drv_dis", c(0.0)},
        {"usb.hs.thsr", c(560.0)},
        {"usb.hs.thsf", c(560.0)},
        {"tx.chirp.dm", c(800.0)},
        {"usb.hs.vchirpk", c(-800.0)},
        {"usb.fs.tfr", c(11.5)},
        {"usb.fs.tff", c(11.7)},
        {"usb.fs.tfrfm", c(98.0)},
        {"tx.fsls.vcrs", c(1.65)},
        {"usb.ls.tlr", c(120.0)},
        {"usb.ls.tlf", c(125.0)},
        {"usb.ls.tlrfm", c(96.0)},
        {"tx.term.dp_pullup", c(3.3)},
        {"usb.rpd", c(15.0)},
        {"rx.bias.v_eth", c(1.18)},
        {"rx.bias.ep_em", c(0.75)},
        {"rx.dac.v_sq_reset", [b] { return b->rx_regs.get("DAC_SQ") / 1000.0; }},
        {"rx.dac.v_disc_reset", [b] { return b->rx_regs.get("DAC_DC") / 1000.0; }},
        {"pll.rail.v5a", c(5.02)},
        {"pll.rail.vp", c(4.5)},
        {"pll.spur.ref", c(-80.0)},
        {"pll.pn.100k", c(-118.0)},
        {"cdr.rail.v5a", c(5.02)},
        {"cdr.supply.i_ecl", c(0.45)},
    };
}

const std::vector<ConfirmHook>& confirm_hooks() {
    static const std::vector<ConfirmHook> h{
        {"Fit R134 / R135", [](AioBoard& b) { b.p.host_load = true; }},
        {"Remove R134 / R135", [](AioBoard& b) { b.p.host_load = false; }},
        {"Fit the 1.5 k D- pull-up", [](AioBoard& b) { b.line->dm_pullup = true; }},
        {"Remove the 1.5 k D- pull-up", [](AioBoard& b) { b.line->dm_pullup = false; }},
    };
    return h;
}

}  // namespace afe::emu
