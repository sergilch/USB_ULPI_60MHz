// blocks.cpp - see blocks.hpp (same register traffic as blocks.py)
#include "afe/blocks.hpp"

#include "afe/usb.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <stdexcept>

namespace afe {

double py_round(double x, int ndigits) {
    if (!std::isfinite(x)) return x;
    if (ndigits == 0) return std::nearbyint(x);
    // CPython rounds the exact decimal value of x correctly; the %.*f conversion of glibc / MSVC
    // also rounds the exact binary value (half to even), so they agree.
    char b[64];
    std::snprintf(b, sizeof b, "%.*f", ndigits, x);
    return std::strtod(b, nullptr);
}

// ====================================================================== base
BlockDriver::BlockDriver(Link& link, std::string_view name, Json calib)
    : link_(link), rb_(regmap::block(name)), calib_(calib.is_null() ? Json::object() : std::move(calib)) {}

bool BlockDriver::is_selected() {
    try {
        return link_.read_id() == rb_.id;
    } catch (const LinkError&) {
        return false;
    }
}

RegValues BlockDriver::read(const std::vector<std::string>& names) {
    std::vector<std::string> ns = names;
    if (ns.empty())
        for (const auto& r : rb_.registers)
            if (r.access != regmap::Access::WO) ns.emplace_back(r.name);
    RegValues vals = link_.read_regs(rb_, ns);
    double t = clock().now();
    for (const auto& [k, v] : vals) shadow_[k] = Shadow{v, t};
    return vals;
}

std::uint32_t BlockDriver::get(const std::string& name) { return read({name})[name]; }

std::uint32_t BlockDriver::field(const std::string& reg, const std::string& fname, bool fresh) {
    std::uint32_t v;
    auto it = shadow_.find(reg);
    if (fresh || it == shadow_.end())
        v = get(reg);
    else
        v = it->second.value;
    return regmap::field(regmap::reg(rb_, reg), fname).get(v);
}

void BlockDriver::write(const std::string& name, std::uint32_t value, bool verify) {
    const auto& r = regmap::reg(rb_, name);
    link_.write_reg(rb_, r, value, verify);
    if (r.access == regmap::Access::RW) shadow_[name] = Shadow{r.readback(value), clock().now()};
}

void BlockDriver::set(const std::vector<RegSetting>& regs, bool verify) {
    for (const auto& s : regs) {
        if (s.value) {
            write(s.reg, *s.value, verify);
        } else {
            std::uint32_t nv = link_.write_fields(rb_, s.reg, s.fields, verify);
            shadow_[s.reg] = Shadow{regmap::reg(rb_, s.reg).readback(nv), clock().now()};
        }
    }
}

void BlockDriver::pulse(const std::string& reg, const std::string& fname) { link_.pulse(rb_, reg, fname); }

Json BlockDriver::decode(const std::string& name, std::optional<std::uint32_t> value) {
    const auto& r = regmap::reg(rb_, name);
    std::uint32_t v = value ? *value : get(name);
    Json out = Json::object();
    for (const auto& f : r.fields) {
        std::uint32_t x = f.get(v);
        if (!f.enums.empty())
            out[f.name] = regmap::label(f, x);
        else
            out[f.name] = static_cast<long long>(x);
    }
    return out;
}

// ====================================================================== TX
int TxDriver::speed_code(const std::string& speed) {
    if (speed == "HS") return 0;
    if (speed == "FS") return 1;
    if (speed == "LS") return 2;
    if (speed == "FS_RATE") return 3;
    throw std::invalid_argument("speed " + speed);
}

void TxDriver::start(const std::string& pattern, const std::string& speed, bool rpt, std::optional<std::uint32_t> length,
                     std::optional<std::uint32_t> gap) {
    if (before_start && !field("CTRL", "DRV_DIS", false)) before_start(*this);
    if (length) write("LEN", *length);
    if (gap) write("GAP", *gap);
    set("PATTERN", {{"PATTERN", pattern}});
    const auto& ctrl = regmap::reg(rb_, "CTRL");
    std::uint32_t v = regmap::rmw_base(ctrl, get("CTRL"));
    v = regmap::field(ctrl, "GO").put(v, 0);
    v = regmap::field(ctrl, "SPEED").put(v, static_cast<std::uint32_t>(speed_code(speed)));
    v = regmap::field(ctrl, "RPT").put(v, rpt ? 1 : 0);
    write("CTRL", v);   // GO = 0 first: a clean rising edge
    write("CTRL", regmap::field(ctrl, "GO").put(v, 1));
}

const std::vector<std::string>& TxDriver::presets() {
    static const std::vector<std::string> p{"hs_test_j", "hs_test_k", "hs_test_packet", "chirp_k",
                                            "fs_user", "ls_user", "se0_idle", "off"};
    return p;
}

void TxDriver::preset(const std::string& name) {
    const auto& p = presets();
    if (std::find(p.begin(), p.end(), name) == p.end()) throw std::invalid_argument("preset " + name);
    stop();
    if (name == "off") {
        idle();
        write("TERM", 0);
        return;
    }
    set("CTRL", {{"DRV_DIS", std::int64_t{0}}, {"SYNC_DIS", std::int64_t{0}}});
    if (name == "hs_test_j" || name == "hs_test_k" || name == "hs_test_packet" || name == "se0_idle")
        set("TERM", {{"DP_PULLUP_EN", std::int64_t{0}}, {"HS_TERM_EN", std::int64_t{1}}, {"FS_RX_EN", std::int64_t{0}}});
    if (name == "hs_test_j") {
        start("TEST_J", "HS", true, 64, 0);
    } else if (name == "hs_test_k") {
        start("TEST_K", "HS", true, 64, 0);
    } else if (name == "hs_test_packet") {
        start("TEST_PACKET", "HS", true, std::nullopt, 256);
    } else if (name == "chirp_k") {   // device chirp: pull-up on, termination off
        set("TERM", {{"DP_PULLUP_EN", std::int64_t{1}}, {"HS_TERM_EN", std::int64_t{0}}, {"FS_RX_EN", std::int64_t{1}}});
        start("CHIRP_K", "HS", false, 60000);
    } else if (name == "fs_user" || name == "ls_user") {
        set("TERM", {{"DP_PULLUP_EN", std::int64_t{0}}, {"HS_TERM_EN", std::int64_t{0}}, {"FS_RX_EN", std::int64_t{1}}});
        if (user_buffer.empty()) load_buffer(usb::sof(0x123));
        auto n = static_cast<std::uint32_t>(user_buffer.size());
        start("USER", name == "fs_user" ? "FS" : "LS", true, n, 6000);
    }
}

void TxDriver::stop() { set("CTRL", {{"GO", std::int64_t{0}}, {"RPT", std::int64_t{0}}}); }

void TxDriver::idle() { set("CTRL", {{"GO", std::int64_t{0}}, {"RPT", std::int64_t{0}}, {"DRV_DIS", std::int64_t{1}}}); }

void TxDriver::load_buffer(const Bytes& data) {
    if (data.empty() || data.size() > 64) throw std::invalid_argument("user buffer holds 1..64 bytes");
    write("BUF_ADDR", 0);
    Bytes frame;
    std::uint8_t a = regmap::reg(rb_, "BUF_DATA").addr;
    for (auto b : data) {
        frame.push_back(Link::WRITE);
        frame.push_back(a);
        frame.push_back(b);
    }
    link_.transport().write(frame);   // one transfer, auto-increment
    user_buffer = data;
}

void TxDriver::dac_override(std::optional<int> code) {
    if (!code) {
        write("DAC", 0);
        return;
    }
    if (*code < 0 || *code > 4095) throw std::invalid_argument("DAC code 0..4095");
    auto hi = static_cast<std::uint8_t>((*code >> 8) & 0x0F);
    std::uint8_t addr = regmap::reg(rb_, "DAC").addr;
    link_.write_raw(static_cast<std::uint8_t>(addr + 1), hi);
    link_.write_raw(addr, static_cast<std::uint8_t>(*code & 0xFF));
    link_.write_raw(static_cast<std::uint8_t>(addr + 1), static_cast<std::uint8_t>(hi | 0x80));
    shadow_["DAC"] = Shadow{static_cast<std::uint32_t>(*code) | 0x8000u, clock().now()};
}

std::string TxDriver::line_state() {
    Json st = status();
    auto dp = st["RXDP"].as_int(), dm = st["RXDM"].as_int();
    auto speed = field("CTRL", "SPEED");
    if (dp && dm) return "SE1";
    if (!dp && !dm) return "SE0";
    auto j = speed == 2 ? dm : dp;   // LS: J = D- high
    return j ? "J" : "K";
}

Json TxDriver::summary() {
    auto v = read({"CTRL", "PATTERN", "TRIM_TX", "DAC", "TERM", "STATUS", "PKT_CNT"});
    std::uint32_t dac = v["DAC"];
    int code = (dac & 0x8000) ? static_cast<int>(dac & 0xFFF) : amp_code(static_cast<int>(v["TRIM_TX"] & 0xF));
    Json o = Json::object();
    o["ctrl"] = decode("CTRL", v["CTRL"]);
    o["pattern"] = decode("PATTERN", v["PATTERN"])["PATTERN"];
    o["v_ctl_mV"] = code * 0.5;
    o["term"] = decode("TERM", v["TERM"]);
    o["status"] = decode("STATUS", v["STATUS"]);
    o["pkt_cnt"] = static_cast<long long>(v["PKT_CNT"]);
    return o;
}

// ====================================================================== RX
Json CaptureMeta::to_json() const {
    Json j = Json::object();
    j["trig"] = trig;
    j["pre"] = pre;
    j["aw"] = aw;
    j["trig_addr"] = trig_addr;
    j["tap_m"] = tap_m;
    j["tap_s"] = tap_s;
    return j;
}

std::pair<double, double> RxDriver::trips_mv() {
    auto v = read({"DAC_SQ", "DAC_DC"});
    return {v["DAC_SQ"] * calib_.get_double("sq_ratio", SQ_RATIO), v["DAC_DC"] * calib_.get_double("dc_ratio", DC_RATIO)};
}

void RxDriver::set_thresholds(std::optional<int> v_sq, std::optional<int> v_disc) {
    if (v_sq) write("DAC_SQ", static_cast<std::uint32_t>(*v_sq), true);
    if (v_disc) write("DAC_DC", static_cast<std::uint32_t>(*v_disc), true);
}

std::pair<std::uint32_t, std::uint32_t> RxDriver::counters() {
    auto v = read({"SQ_CNT", "DC_CNT"});
    return {v["SQ_CNT"], v["DC_CNT"]};
}

void RxDriver::arm(const std::string& trig, int pre) {
    write("PRE", static_cast<std::uint32_t>(pre), true);
    set("TRIG", {{"SRC", trig}});
    pulse("TRIG", "ARM");
}

bool RxDriver::wait_done(double timeout, double poll) {
    double t_end = clock().now() + timeout;
    while (clock().now() < t_end) {
        if (status()["DONE"].as_int()) return true;
        clock().sleep(poll);
    }
    return false;
}

std::pair<std::vector<std::uint32_t>, CaptureMeta> RxDriver::capture(const std::string& trig, int pre, double timeout,
                                                                     bool verify) {
    arm(trig, pre);
    if (!wait_done(timeout)) {
        char b[64];
        std::snprintf(b, sizeof b, "no trigger within %.1f s", timeout);
        throw TriggerTimeout(b);
    }
    CaptureMeta m;
    m.trig = trig;
    m.pre = pre;
    m.aw = static_cast<int>(get("AW"));
    m.trig_addr = static_cast<int>(get("TRIG_ADDR"));
    m.tap_m = static_cast<int>(get("TAP_M"));
    m.tap_s = static_cast<int>(get("TAP_S"));
    auto words = link_.dump(0, 1u << m.aw, verify, 0, &rb_);
    return {std::move(words), m};
}

Json RxDriver::summary() {
    auto v = read({"CTRL", "STATUS", "DAC_SQ", "DAC_DC", "SQ_CNT", "DC_CNT", "TAP_M", "TAP_S"});
    double sq = v["DAC_SQ"] * calib_.get_double("sq_ratio", SQ_RATIO);
    double dc = v["DAC_DC"] * calib_.get_double("dc_ratio", DC_RATIO);
    Json o = Json::object();
    o["ctrl"] = decode("CTRL", v["CTRL"]);
    o["status"] = decode("STATUS", v["STATUS"]);
    o["v_sq_mV"] = static_cast<long long>(v["DAC_SQ"]);
    o["sq_trip_mV"] = py_round(sq, 1);
    o["v_disc_mV"] = static_cast<long long>(v["DAC_DC"]);
    o["disc_trip_mV"] = py_round(dc, 1);
    o["sq_cnt"] = static_cast<long long>(v["SQ_CNT"]);
    o["dc_cnt"] = static_cast<long long>(v["DC_CNT"]);
    o["tap_m"] = static_cast<long long>(v["TAP_M"]);
    o["tap_s"] = static_cast<long long>(v["TAP_S"]);
    return o;
}

// ====================================================================== PLL
static double ref_hz(std::uint32_t src, double ext_hz) {
    if (src == 0) return 24e6;
    if (src == 1) return 19.2e6;
    return ext_hz;
}

double PllDriver::f_ref(double ext_hz) { return ref_hz(field("CTRL", "REFSRC"), ext_hz); }

double PllDriver::f_bit(double ext_hz, bool wait) {
    if (wait) clock().sleep(2.2 * regmap::pll::T_FCNT_GATE_REF_CYCLES / f_ref(ext_hz));
    return 8.0 * get("FCNT") * f_ref(ext_hz) / 16384.0;
}

void PllDriver::enable(bool on) { set("CTRL", {{"PLL_EN", std::int64_t{on ? 1 : 0}}}); }

void PllDriver::set_refsel(const std::string& refsel, bool real26) {
    std::uint32_t rs;
    if (refsel == "REF_19M2") rs = 0;
    else if (refsel == "REF_24M") rs = 1;
    else if (refsel == "REF_26M") rs = 2;
    else rs = static_cast<std::uint32_t>(std::stoi(refsel));
    write("REFSEL", rs | (real26 ? 0x80u : 0u), true);
}

void PllDriver::set_open_loop(bool on, std::optional<int> dac_mv) {
    if (dac_mv) write("DAC", static_cast<std::uint32_t>(*dac_mv), true);
    set("CTRL", {{"OPEN_LOOP", std::int64_t{on ? 1 : 0}}});
}

std::pair<std::uint32_t, std::uint32_t> PllDriver::lock_cycle(double off_s, double settle_s) {
    enable(false);
    clock().sleep(off_s + 0.002);
    enable(true);
    clock().sleep(settle_s);
    auto v = read({"T_LOCK", "T_DLD"});
    return {v["T_LOCK"], v["T_DLD"]};
}

Json PllDriver::summary_ext(double ext_hz) {
    auto v = read({"CTRL", "REFSEL", "STATUS", "ADC", "FCNT", "T_LOCK", "T_DLD", "PHASE", "PH_ERR"});
    double fref = ref_hz((v["CTRL"] >> 2) & 3, ext_hz);
    Json o = Json::object();
    o["ctrl"] = decode("CTRL", v["CTRL"]);
    o["refsel"] = decode("REFSEL", v["REFSEL"]);
    o["status"] = decode("STATUS", v["STATUS"]);
    o["f_bit_MHz"] = py_round(8.0 * v["FCNT"] * fref / 16384 / 1e6, 4);
    o["vtune_V"] = py_round(v["ADC"] * ADC_V, 3);
    o["t_lock_us"] = static_cast<long long>(v["T_LOCK"]);
    o["t_dld_us"] = static_cast<long long>(v["T_DLD"]);
    o["phase"] = decode("PHASE", v["PHASE"]);
    o["ph_err"] = static_cast<long long>(v["PH_ERR"]);
    return o;
}

// ====================================================================== CDR
double CdrDriver::freq_hz(bool wait) {
    if (wait) clock().sleep(2.2 * gate_s());
    return 8.0 * get("FCNT") * F_SYS / static_cast<double>(1 << 20);
}

void CdrDriver::enable(bool on) { set("CTRL", {{"CDR_EN", std::int64_t{on ? 1 : 0}}}); }

void CdrDriver::set_data_source(const std::string& src) {
    set("CTRL", {{"DSRC_FPGA", std::int64_t{src == "fpga" ? 1 : 0}}, {"DSRC_RX", std::int64_t{src == "rx" ? 1 : 0}}});
}

void CdrDriver::set_coarse_source(const std::string& src) {
    std::string e = src;
    if (src == "open") e = "OPEN";
    else if (src == "ext" || src == "pll") e = "EXT";
    else if (src == "dac") e = "DAC_B";
    set("CTRL", {{"CSRC", e}});
}

void CdrDriver::set_va(int mv) { write("DACA", static_cast<std::uint32_t>(std::clamp(mv, 0, 4095)), true); }
void CdrDriver::set_coarse(int mv) { write("DACB", static_cast<std::uint32_t>(std::clamp(mv, 0, 4095)), true); }

void CdrDriver::set_txmode(const std::string& mode, std::optional<int> txlen, std::optional<int> txgap) {
    if (txlen) write("TXLEN", static_cast<std::uint32_t>(*txlen));
    if (txgap) write("TXGAP", static_cast<std::uint32_t>(*txgap));
    set("TXMODE", {{"TXMODE", mode}});
}

std::map<std::string, std::uint32_t> CdrDriver::counters(bool wait) {
    if (wait) clock().sleep(5 * regmap::cdr::T_SNAPSHOT_US * 1e-6 + 0.002);
    auto v = read({"TXPKT", "RXPKT", "RXOK", "LOSTS", "LOSTMAX", "LOSTMIN", "PBITS", "PERR"});
    std::map<std::string, std::uint32_t> out;
    for (const auto& [k, x] : v) {
        std::string l = k;
        std::transform(l.begin(), l.end(), l.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        out[l] = x;
    }
    return out;
}

Ber CdrDriver::ber(double pbits, double perr) {
    double bits = 8 * pbits;
    double err = perr / 3.0;   // PRBS7 self-synchronising checker: 3 per error
    if (bits == 0) return {bits, err, std::nullopt, std::nullopt};
    return {bits, err, err ? err / bits : 0.0, err ? std::nullopt : std::optional<double>(3.0 / bits)};
}

Json CdrDriver::summary() {
    auto v = read({"CTRL", "TXMODE", "IDLY", "DACA", "DACB", "STATUS", "ADC", "FCNT"});
    double f = 8.0 * v["FCNT"] * F_SYS / static_cast<double>(1 << 20);
    auto c = counters(false);
    Json o = Json::object();
    o["ctrl"] = decode("CTRL", v["CTRL"]);
    o["txmode"] = decode("TXMODE", v["TXMODE"])["TXMODE"];
    o["idly"] = static_cast<long long>(v["IDLY"]);
    o["v_a_mV"] = static_cast<long long>(v["DACA"]);
    o["v_coarse_mV"] = static_cast<long long>(v["DACB"]);
    o["status"] = decode("STATUS", v["STATUS"]);
    o["cdr_ch_out_V"] = py_round(v["ADC"] * ADC_V, 3);
    o["clk_rx_MHz"] = py_round(f / 1e6, 4);
    o["ppm"] = f ? Json(py_round((f / 480e6 - 1) * 1e6, 1)) : Json();
    Json cj = Json::object();
    for (const char* k : {"txpkt", "rxpkt", "rxok", "losts", "lostmax", "lostmin", "pbits", "perr"})
        cj[k] = static_cast<long long>(c[k]);
    o["counters"] = cj;
    return o;
}

// ====================================================================== factory
std::unique_ptr<BlockDriver> make_driver(const std::string& name, Link& link, Json calib) {
    if (name == "TX") return std::make_unique<TxDriver>(link, std::move(calib));
    if (name == "RX") return std::make_unique<RxDriver>(link, std::move(calib));
    if (name == "PLL") return std::make_unique<PllDriver>(link, std::move(calib));
    if (name == "CDR") return std::make_unique<CdrDriver>(link, std::move(calib));
    throw std::invalid_argument("block " + name);
}

std::unique_ptr<BlockDriver> driver_for(Link& link, Json calib) {
    return make_driver(std::string(link.identify().name), link, std::move(calib));
}

std::unique_ptr<BlockDriver> wait_for_block(Link& link, const std::string& name,
                                            const std::function<void(const std::string&)>& prompt, double timeout,
                                            double poll) {
    const auto& want = regmap::block(name);
    if (prompt)
        prompt("Set SW1:SW0 = " + std::to_string(want.sw >> 1) + std::to_string(want.sw & 1) + " (" + name + " block)");
    double t_end = link.clock().now() + timeout;
    while (link.clock().now() < t_end) {
        try {
            if (link.read_id() == want.id) return make_driver(name, link);
        } catch (const LinkError&) {
            try {
                link.resync();
            } catch (const LinkError&) {
            }
        }
        link.clock().sleep(poll);
    }
    throw BlockMismatch(want, link.read_id());
}

}  // namespace afe
