// emu_models.cpp - TX / RX / PLL / CDR behaviour (models.py), same expressions in the same order
#include <algorithm>
#include <cmath>

#include "afe/emulator.hpp"
#include "afe/usb.hpp"

namespace afe::emu {

namespace {
std::uint64_t b2u(bool b) { return b ? 1u : 0u; }
}  // namespace

// ====================================================================== TX
static double tx_rate(std::uint32_t sp) {
    switch (sp) {
    case 0: return F_HS;
    case 1: return F_FS;
    case 2: return F_LS;
    default: return F_FS;
    }
}

std::uint32_t TxModel::speed() const { return regs->f("CTRL", "SPEED"); }

int TxModel::body_bytes() const {
    std::uint32_t pat = regs->f("PATTERN", "PATTERN");
    if (pat == 0) return 56;
    int n = static_cast<int>(regs->get("LEN"));
    if (pat == 5) return n + 3;
    return pat == 1 ? std::max(1, std::min(64, n)) : std::max(1, n);
}

double TxModel::packet_time() {
    std::uint32_t sp = speed();
    std::uint32_t pat = regs->f("PATTERN", "PATTERN");
    bool sync = !regs->f("CTRL", "SYNC_DIS");
    std::uint32_t n = regs->get("LEN");
    PtKey key{sp, pat, sync, n, pat == 1 ? buf : std::array<std::uint8_t, 64>{}};
    if (!pt_key_ || !(*pt_key_ == key)) {
        auto pkt = usb::tx_packet(static_cast<int>(pat), static_cast<int>(n), usb::Bytes(buf.begin(), buf.end()));
        double nbits = pkt ? static_cast<double>(usb::line_bits(*pkt, sp == 0, sync).size())
                           : static_cast<double>(std::max<std::uint32_t>(1, n) * 8);
        pt_key_ = key;
        pt_ = nbits / tx_rate(sp);
    }
    return pt_;
}

double TxModel::cycle_time() { return packet_time() + (regs->get("GAP") + 4) * TICK; }

void TxModel::update_dac() {
    std::uint32_t ovr = regs->get("DAC");
    if (ovr & 0x8000) {
        dac_code = static_cast<int>(ovr & 0xFFF);
    } else {
        int amp = static_cast<int>(regs->f("TRIM_TX", "TX_AMP"));
        dac_code = std::max(0, std::min(4095, 1200 + (amp - 8) * 30));
    }
}

long TxModel::packets_total(double tt) {
    if (!running) return pkts_done;
    double ct = cycle_time();
    long n = static_cast<long>(py_floordiv(tt - t_start, ct)) + (py_mod(tt - t_start, ct) >= packet_time() ? 1 : 0);
    if (single) n = std::min(n, 1L);
    return pkts_done + n;
}

void TxModel::stop_at(double tt) {
    pkts_done = packets_total(tt);
    running = false;
    t_stop = tt;
}

void TxModel::step(double t0, double t1) {
    long n0 = packets_total(t0);
    bool on_line = drives_line(t0) && speed() == 0 && regs->f("PATTERN", "PATTERN") != 4;
    bool on_any = drives_line(t0);
    if (running && single && t1 >= t_start + packet_time()) {
        pkts_done += 1;   // exactly one (no float rounding at the end)
        running = false;
        t_stop = t_start + packet_time();
    }
    long n = packets_total(t1) - n0;
    if (on_line) hs_bursts += n;
    if (on_any) bursts += n;
}

bool TxModel::drives_line(double) const { return running && !regs->f("CTRL", "DRV_DIS"); }

void TxModel::on_write(const regmap::Register& r, std::uint32_t old, std::uint32_t nw, int, std::uint8_t, double tt) {
    if (r.name == "CTRL") {
        std::uint32_t go0 = old & 1, go1 = nw & 1;
        if (go1 && !go0) {
            if (running) stop_at(tt);
            running = true;
            t_start = tt;
            single = !(nw & 2);
            if (!((nw >> 5) & 1)) board.line->note_start(board, tt);   // DRV_DIS = 0: it will drive the line
        } else if (!go1 && go0 && running && !single) {
            stop_at(tt);
        }
    } else if (r.name == "TRIM_TX" || r.name == "DAC") {
        update_dac();
    }
}

void TxModel::on_wo(const regmap::Register& r, std::uint8_t b, double) {
    if (r.name == "BUF_DATA") {
        std::uint32_t a = regs->get("BUF_ADDR");
        buf[a & 0x3F] = b;
        regs->store_set("BUF_ADDR", (a + 1) & 0x3F);
    }
}

std::uint64_t TxModel::ro_value(const std::string& reg, double tt) {
    if (reg == "STATUS") {
        Line& line = *board.line;
        std::uint32_t rx_on = regs->f("TERM", "FS_RX_EN");
        auto [dp, dm] = rx_on ? line.fs_levels() : std::pair<int, int>{0, 0};
        std::uint64_t busy = b2u(running);
        return busy | (b2u(drives_line(tt)) << 1) | (1u << 2) | (b2u(dp && !dm) << 3) | (static_cast<std::uint64_t>(dp) << 4) |
               (static_cast<std::uint64_t>(dm) << 5) | (static_cast<std::uint64_t>(board.vbus()) << 6);
    }
    if (reg == "PKT_CNT") return static_cast<std::uint64_t>(packets_total(tt)) & 0xFF;
    return 0;
}

// ====================================================================== RX
double RxModel::sq_trip_mv() const { return board.p.sq_ratio * regs->get("DAC_SQ"); }
double RxModel::dc_trip_mv() const { return board.p.dc_ratio * regs->get("DAC_DC"); }

void RxModel::step(double t0, double t1) {
    Line& line = *board.line;
    long b = line.bursts(t1);
    long n = b - last_bursts;
    last_bursts = b;
    if (!regs->f("CTRL", "RX_EN")) return;
    talker = n > 0 ? line.recent_talker(t1, std::max(0.005, t1 - t0)) : line.recent_talker(t1);
    double amp = (n > 0 && talker) ? line.amplitude_mv(&board, talker) : 0.0;
    long sq = (n > 0 && amp > sq_trip_mv()) ? n : 0;
    long dc = (n > 0 && amp > dc_trip_mv()) ? n : 0;
    sq_cnt = static_cast<std::uint32_t>((sq_cnt + static_cast<std::uint64_t>(sq)) & 0xFFFF);
    dc_cnt = static_cast<std::uint32_t>((dc_cnt + static_cast<std::uint64_t>(dc)) & 0xFFFF);
    if (armed && !done) {
        std::uint32_t src = regs->f("TRIG", "SRC");
        if ((src == 1 && sq) || (src == 2 && dc) || (src == 3 && n > 0)) trigger();
    }
}

void RxModel::trigger() {
    armed = false;
    done = true;
    capture_id += 1;
    trig_addr = static_cast<std::uint32_t>((capture_id * 2731 + 517) & 0x1FFF);
    trig_src = regs->f("TRIG", "SRC");
    cap = build_capture(board, *regs, trig_src, 1u << 13, capture_id, talker, true);
}

void RxModel::on_pulse(const regmap::Field& f, double tt) {
    if (f.name == "ARM") {
        armed = true;
        done = false;
        if (regs->f("TRIG", "SRC") == 0) {
            talker = board.line->recent_talker(tt);
            trigger();
        }
    }
}

std::uint64_t RxModel::ro_value(const std::string& reg, double tt) {
    if (reg == "STATUS") {
        Line& line = *board.line;
        bool en = regs->f("CTRL", "RX_EN") != 0;
        double amp = line.active(tt) ? line.amplitude_mv(&board) : 0.0;
        bool active = en && amp > sq_trip_mv();
        bool disc = en && amp > dc_trip_mv();
        return 1u | (1u << 1) | (b2u(armed) << 2) | (b2u(done) << 3) | (static_cast<std::uint64_t>(board.vbus()) << 4) |
               (b2u(!active) << 5) | (b2u(disc) << 6);
    }
    if (reg == "TRIG_ADDR") return trig_addr;
    if (reg == "SQ_CNT") return sq_cnt;
    if (reg == "DC_CNT") return dc_cnt;
    return 0;
}

std::uint32_t RxModel::dump_word(std::uint32_t index) {
    if (cap.empty()) return 0;   // never triggered
    return cap[index & 0x1FFF];
}

// ====================================================================== PLL
double PllModel::board_p_replica() const { return board.p.pll_replica_gain; }

double PllModel::f_ref() const {
    std::uint32_t src = regs->f("CTRL", "REFSRC");
    if (src == 0) return 24e6;
    if (src == 1) return 19.2e6;
    return board.p.ext_ref_hz;
}

double PllModel::vco_hz(double v) const { return F_HS + board.p.pll_kvco * (v - board.p.pll_v480); }

std::pair<double, double> PllModel::target_v() const {
    double f = f_ref() / prog[0] * 2 * prog[1];
    return {board.p.pll_v480 + (f - F_HS) / board.p.pll_kvco, f};
}

bool PllModel::enabled() const { return regs->f("CTRL", "PLL_EN") != 0; }

PllModel::State PllModel::state(double tt) const {
    if (!enabled()) return {0.0, 0.0, false};
    if (open_prog) {
        double v = regs->get("DAC") / 1000.0;
        v = std::min(std::max(v, 0.0), 4.5);
        return {v, vco_hz(v), false};
    }
    auto [v, f] = target_v();
    if (0.3 <= v && v <= 4.4) return {v, f, (tt - t_en) >= board.p.pll_t_lock};
    v = v > 4.4 ? 4.5 : 0.3;
    return {v, vco_hz(v), false};
}

void PllModel::step(double, double t1) {
    bool locked = state(t1).locked;
    if (enabled() && locked && !lock_seen) {
        lock_seen = t_en + board.p.pll_t_lock;
        dld_seen = t_en + board.p.pll_t_dld;
    }
    if (was_locked && !locked) lol = true;
    was_locked = locked;
}

void PllModel::program() {
    prog = {regs->get("R_DIV"), regs->get("N_DIV"), regs->get("CPI")};
    open_prog = regs->f("CTRL", "OPEN_LOOP") != 0;
    regs->event("adf_le");
}

void PllModel::on_write(const regmap::Register& r, std::uint32_t old, std::uint32_t nw, int, std::uint8_t, double tt) {
    if (r.name == "CTRL") {
        if ((nw & 1) && !(old & 1)) {
            t_en = tt;
            lock_seen.reset();
            dld_seen.reset();
            restarts += 1;
        }
        if ((nw ^ old) & 2) program();
    } else if (r.name == "REFSEL") {
        std::uint32_t rs = nw & 3, r26 = (nw >> 7) & 1;
        std::array<std::uint32_t, 3> v;
        if (rs == 2 && r26)
            v = {13, 120, 7};
        else if (rs == 0)
            v = {2, 25, 4};
        else
            v = {1, 10, 1};
        regs->store_set("R_DIV", v[0]);
        regs->store_set("N_DIV", v[1]);
        regs->store_set("CPI", v[2]);
        program();
    }
}

void PllModel::on_wo(const regmap::Register& r, std::uint8_t, double) {
    if (r.name == "PROG") program();
}

void PllModel::on_pulse(const regmap::Field& f, double) {
    if (f.name == "LOL_CLR") lol = false;
}

std::uint64_t PllModel::ro_value(const std::string& reg, double tt) {
    State s = state(tt);
    std::uint32_t rs = regs->f("REFSEL", "REFSEL");
    if (reg == "STATUS") {
        std::uint32_t muxsel = regs->f("MUXSEL", "MUXSEL");
        std::uint64_t mux = muxsel == 1 ? b2u(s.locked) : (static_cast<std::uint64_t>(static_cast<long long>(tt * 1e6)) & 1);
        bool refsel_err = enabled() && !open_prog && !s.locked && (tt - t_en) > 2 * board.p.pll_t_lock;
        bool alive = enabled() && s.f > 0;
        return 1u | (b2u(s.locked) << 1) | (b2u(lol) << 2) | (b2u(refsel_err) << 3) | (mux << 4) |
               (b2u(s.locked && restarts > 0) << 6) | (b2u(alive) << 7);
    }
    if (reg == "ADC") return static_cast<std::uint64_t>(std::max(0L, std::min(4095L, py_int_round(s.v * 4096 / 5.02))));
    if (reg == "FCNT") {
        if (s.f <= 0) return 0;
        return static_cast<std::uint64_t>(py_int_round(s.f / 8 * 16384 / f_ref())) & 0xFFFFFF;
    }
    if (reg == "T_LOCK") return lock_seen ? static_cast<std::uint64_t>(py_int_round((*lock_seen - t_en) * 1e6)) : 0xFFFF;
    if (reg == "T_DLD") return dld_seen ? static_cast<std::uint64_t>(py_int_round((*dld_seen - t_en) * 1e6)) : 0xFFFF;
    if (reg == "PHASE") {
        bool ok = s.locked && restarts > 0;
        return (b2u(ok) << 7) | (ok ? static_cast<std::uint64_t>((restarts * 5 + 3) % 8) : 0);
    }
    if (reg == "PH_ERR") return 0;
    if (reg == "FB_DIV") return rs == 0 ? 25 : 20;
    return 0;
}

// ====================================================================== CDR
bool CdrModel::alive() const { return regs->f("CTRL", "CDR_EN") && !regs->f("CTRL", "VCO_OFF"); }

double CdrModel::coarse_v(double tt) const {
    std::uint32_t cs = regs->f("CTRL", "CSRC");
    if (cs == 2) return regs->get("DACB") / 1000.0;
    if (cs == 1) return board.pll.cdr_ch_out_v(tt);
    return board.p.cdr_open_coarse_v;   // switch open: the input's bias network
}

double CdrModel::free_hz(double tt) const {
    const BoardParams& p = board.p;
    double f = F_HS * (1 + p.cdr_offset_ppm * 1e-6);
    f += p.cdr_kc * (coarse_v(tt) - 3.12);
    f += p.cdr_kva * (regs->get("DACA") / 1000.0 - 2.6);
    return f;
}

CdrModel::Src CdrModel::data_source() const {
    if (regs->f("CTRL", "DSRC_FPGA")) return regs->get("TXMODE") ? Src::Fpga : Src::None;
    if (regs->f("CTRL", "DSRC_RX")) return Src::Rx;
    return Src::None;   // SMA: nothing connected in the emulator
}

double CdrModel::data_ppm(double tt) {
    if (data_source() == Src::Rx) {
        auto tk = board.line->talkers(tt);
        if (!tk.empty()) return tk[0]->p.clk_ppm;
    }
    return board.p.clk_ppm;
}

bool CdrModel::locked(double tt) {
    if (!alive() || regs->f("CTRL", "FF_SET")) return false;
    Src src = data_source();
    if (src == Src::None) return false;
    if (src == Src::Rx && !board.line->hs_active(tt)) return false;
    return std::abs(ppm(tt) - data_ppm(tt)) < board.p.cdr_pull_ppm;
}

int CdrModel::lost_bits(double tt) {
    return std::min(31, 3 + static_cast<int>(std::abs(ppm(tt) - data_ppm(tt)) / 400));
}

double CdrModel::pkt_time() const {
    return (regs->get("TXLEN") + 1 + 4 + 2) * 8 / F_HS + 4 * (regs->get("TXGAP") + 1) * TICK;
}

double CdrModel::ber() const {
    int tap = static_cast<int>(regs->get("IDLY"));
    int d = std::abs(tap - board.p.cdr_eye_center);
    if (d <= board.p.cdr_eye_half) return 0.0;
    return std::min(0.5, std::pow(10.0, static_cast<double>(-12 + 3 * (d - board.p.cdr_eye_half))));
}

void CdrModel::step(double t0, double t1) {
    double dt = t1 - t0;
    std::uint32_t mode = regs->get("TXMODE");
    bool lk = locked(t1);
    Src src = data_source();
    if (mode == 1) {
        long n_new = static_cast<long>((t1 - t_run) / pkt_time()) - pk_base;
        if (n_new > 0) {
            pk_base += n_new;
            txpkt += static_cast<std::uint32_t>(n_new);
            if (lk && src == Src::Fpga) rx(n_new, true, t1);
        }
    }
    if (src == Src::Rx) {
        long b = board.line->hs_bursts(t1);
        long n = b - last_line_bursts;
        last_line_bursts = b;
        if (n > 0 && lk) rx(n, false, t1);   // the checker expects its own payload
    }
    if (mode == 2 && lk && src == Src::Fpga) {
        double words = dt * 60e6;
        pbits += words;
        perr += words * 8 * ber() * 3;
    }
    txpkt &= 0xFFFFFF;
}

void CdrModel::rx(long n, bool ok, double tt) {
    int lb = lost_bits(tt);
    rxpkt = static_cast<std::uint32_t>((rxpkt + static_cast<std::uint64_t>(n)) & 0xFFFFFF);
    if (ok) rxok = static_cast<std::uint32_t>((rxok + static_cast<std::uint64_t>(n)) & 0xFFFFFF);
    losts = static_cast<std::uint32_t>((losts + static_cast<std::uint64_t>(n) * static_cast<std::uint64_t>(lb)) & 0xFFFFFF);
    lostmax = std::max<std::uint32_t>(lostmax, static_cast<std::uint32_t>(std::min(31, lb + 1)));
    lostmin = std::min<std::uint32_t>(lostmin, static_cast<std::uint32_t>(std::max(0, lb - 1)));
}

void CdrModel::on_write(const regmap::Register& r, std::uint32_t old, std::uint32_t nw, int, std::uint8_t, double tt) {
    if (r.name == "TXMODE" && nw != old) {
        t_run = tt;
        pk_base = 0;
    }
    if (r.name == "CTRL" && ((nw ^ old) & 0x40)) last_line_bursts = board.line->hs_bursts(tt);
}

void CdrModel::on_pulse(const regmap::Field& f, double) {
    if (f.name == "CLR") {
        txpkt = rxpkt = rxok = losts = 0;
        lostmax = 0;
        lostmin = 255;
        pbits = perr = 0.0;
    }
}

std::uint64_t CdrModel::ro_value(const std::string& reg, double tt) {
    bool lk = locked(tt);
    if (reg == "STATUS") {
        bool al = alive();
        bool sync = lk && regs->get("TXMODE") == 2 && ber() < 1e-3;
        bool busy = regs->get("TXMODE") != 0;
        return 1u | (b2u(al) << 1) | (1u << 2) | (b2u(sync) << 3) | (b2u(busy) << 4) | (b2u(al) << 5);
    }
    if (reg == "ADC") {
        double v = lk ? 2.5 + std::max(-2.4, std::min(2.4, -ppm(tt) / 1000.0)) : 2.5;
        return static_cast<std::uint64_t>(py_int_round(v * 4096 / 5.02));
    }
    if (reg == "FCNT") {
        if (!alive()) return 0;
        double f = free_hz(tt);
        if (lk) {   // pulled towards the data rate
            std::uint32_t mode = regs->get("TXMODE");
            double busy = (mode == 2 || mode == 3 || data_source() == Src::Rx) ? 1.0 : 0.5;
            double fd = F_HS * (1 + data_ppm(tt) * 1e-6);
            f = fd + (f - fd) * (1 - busy);
        }
        f /= 1 + board.p.clk_ppm * 1e-6;   // counted against this board's 60 MHz
        return static_cast<std::uint64_t>(py_int_round(f / 8 * (1 << 20) / 60e6)) & 0xFFFFFF;
    }
    if (reg == "TXPKT") return txpkt;
    if (reg == "RXPKT") return rxpkt;
    if (reg == "RXOK") return rxok;
    if (reg == "LOSTS") return losts;
    if (reg == "LOSTMAX") return lostmax;
    if (reg == "LOSTMIN") return rxpkt ? lostmin : 0;
    if (reg == "PBITS") return static_cast<std::uint64_t>(static_cast<long long>(pbits)) & 0xFFFFFFFF;
    if (reg == "PERR") return static_cast<std::uint64_t>(static_cast<long long>(perr)) & 0xFFFFFFFF;
    return 0;
}

}  // namespace afe::emu
