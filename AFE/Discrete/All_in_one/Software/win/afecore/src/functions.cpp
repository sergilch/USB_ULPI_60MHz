// functions.cpp - sweeps.py, cross.py and general.py; see functions.hpp.  The order of
// every register access follows the prototype (the golden transcripts compare bytes).
#include "afe/functions.hpp"

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <filesystem>
#include <numeric>

namespace afe {

namespace fs = std::filesystem;

// ====================================================================== kwargs
Json kw(std::initializer_list<std::pair<const char*, Json>> items) {
    Json o = Json::object();
    for (const auto& [k, v] : items) o[k] = v;
    return o;
}

Args::Args(const Json& args, std::string func) : args_(args.is_null() ? Json::object() : args), func_(std::move(func)) {
    if (!args_.is_object()) throw ArgumentError(func_ + "(): keyword arguments must be an object");
}

const Json* Args::find(const std::string& k) {
    used_.insert(k);
    const Json* v = args_.find(k);
    return v;
}

bool Args::has(const std::string& k) const { return args_.find(k) != nullptr; }

int Args::i(const std::string& k, int dflt) {
    const Json* v = find(k);
    return v && !v->is_null() ? static_cast<int>(v->as_int()) : dflt;
}
double Args::d(const std::string& k, double dflt) {
    const Json* v = find(k);
    return v && !v->is_null() ? v->as_double() : dflt;
}
bool Args::b(const std::string& k, bool dflt) {
    const Json* v = find(k);
    if (!v || v->is_null()) return dflt;
    return v->is_bool() ? v->as_bool() : v->as_double() != 0.0;
}
std::string Args::s(const std::string& k, const std::string& dflt) {
    const Json* v = find(k);
    return v && !v->is_null() ? v->as_string() : dflt;
}
std::optional<double> Args::od(const std::string& k, std::optional<double> dflt) {
    const Json* v = find(k);
    if (!v) return dflt;
    if (v->is_null()) return std::nullopt;
    return v->as_double();
}
std::optional<std::string> Args::os(const std::string& k, std::optional<std::string> dflt) {
    const Json* v = find(k);
    if (!v) return dflt;
    if (v->is_null()) return std::nullopt;
    return v->as_string();
}
std::vector<int> Args::ilist(const std::string& k, std::vector<int> dflt) {
    const Json* v = find(k);
    if (!v || v->is_null()) return dflt;
    std::vector<int> out;
    for (const auto& x : v->as_array()) out.push_back(static_cast<int>(x.as_int()));
    return out;
}
std::vector<double> Args::dlist(const std::string& k, std::vector<double> dflt) {
    const Json* v = find(k);
    if (!v || v->is_null()) return dflt;
    std::vector<double> out;
    for (const auto& x : v->as_array()) out.push_back(x.as_double());
    return out;
}
std::vector<std::string> Args::slist(const std::string& k, std::vector<std::string> dflt) {
    const Json* v = find(k);
    if (!v || v->is_null()) return dflt;
    std::vector<std::string> out;
    for (const auto& x : v->as_array()) out.push_back(x.as_string());
    return out;
}
Json Args::raw(const std::string& k, Json dflt) {
    const Json* v = find(k);
    return v ? *v : dflt;
}
void Args::check() const {
    for (const auto& [k, v] : args_.as_object())
        if (!used_.count(k)) throw ArgumentError(func_ + "() got an unexpected keyword argument '" + k + "'");
}

std::vector<int> py_range(int start, int stop, int step) {
    std::vector<int> v;
    if (step > 0)
        for (int x = start; x < stop; x += step) v.push_back(x);
    else if (step < 0)
        for (int x = start; x > stop; x += step) v.push_back(x);
    else
        throw std::invalid_argument("range() arg 3 must not be zero");
    return v;
}

Json int_list(const std::vector<int>& v) {
    Json a = Json::array();
    for (int x : v) a.push_back(x);
    return a;
}
Json double_list(const std::vector<double>& v) {
    Json a = Json::array();
    for (double x : v) a.push_back(x);
    return a;
}
Json str_list(const std::vector<std::string>& v) {
    Json a = Json::array();
    for (const auto& x : v) a.push_back(x);
    return a;
}

rxdecode::Meta to_meta(const CaptureMeta& m) {
    return {{"trig", m.trig},
            {"pre", std::to_string(m.pre)},
            {"aw", std::to_string(m.aw)},
            {"trig_addr", std::to_string(m.trig_addr)},
            {"tap_m", std::to_string(m.tap_m)},
            {"tap_s", std::to_string(m.tap_s)}};
}

namespace {

#if defined(__GNUC__)
std::string fmt(const char* f, ...) __attribute__((format(printf, 1, 2)));
#endif
std::string fmt(const char* f, ...) {
    char b[512];
    va_list ap;
    va_start(ap, f);
    std::vsnprintf(b, sizeof b, f, ap);
    va_end(ap);
    return b;
}

Json opt(std::optional<double> v) { return v ? Json(*v) : Json(); }
std::optional<double> optj(const Json& v) {
    if (v.is_number() || v.is_bool()) return v.as_double();
    return std::nullopt;
}
Json dget(const Json& o, const std::string& k) {
    const Json* v = o.find(k);
    return v ? *v : Json();
}
bool truthy(const Json& v) {
    switch (v.type()) {
    case Json::Type::Null: return false;
    case Json::Type::Bool: return v.as_bool();
    case Json::Type::Int: return v.as_int() != 0;
    case Json::Type::Double: return v.as_double() != 0.0;
    case Json::Type::String: return !v.as_string().empty();
    case Json::Type::Array: return !v.as_array().empty();
    case Json::Type::Object: return !v.as_object().empty();
    }
    return false;
}
Json u(std::uint32_t v) { return Json(static_cast<long long>(v)); }
Json num_int(double v) {   // Python int-valued numbers stay ints in the JSON
    return Json(static_cast<long long>(v));
}

double ref_hz(std::uint32_t src, double ext_hz) { return src == 0 ? 24e6 : src == 1 ? 19.2e6 : ext_hz; }

struct Stats {
    std::size_t n = 0;
    double min = 0, mean = 0, max = 0, std = 0;
};
Stats stats_v(const std::vector<double>& v) {
    Stats s;
    s.n = v.size();
    if (v.empty()) return s;
    double sum = 0;
    for (double x : v) sum += x;
    s.mean = sum / static_cast<double>(v.size());
    s.min = *std::min_element(v.begin(), v.end());
    s.max = *std::max_element(v.begin(), v.end());
    if (v.size() > 1) {
        double q = 0;
        for (double x : v) q += std::pow(x - s.mean, 2.0);
        s.std = std::pow(q / static_cast<double>(v.size() - 1), 0.5);
    }
    return s;
}

// Python min() / max() keep the first of equal elements
template <class T, class K>
std::size_t argbest(const std::vector<T>& v, K key, bool want_max) {
    std::size_t best = 0;
    for (std::size_t i = 1; i < v.size(); ++i)
        if (want_max ? key(v[i]) > key(v[best]) : key(v[i]) < key(v[best])) best = i;
    return best;
}

}  // namespace

namespace fn {

// ====================================================================== helpers
Crossing crossing(const std::vector<double>& xs, const std::vector<double>& ys, double target) {
    for (std::size_t i = 1; i < xs.size(); ++i) {
        double y0 = ys[i - 1], y1 = ys[i];
        if ((y0 - target) * (y1 - target) <= 0 && y1 != y0) {
            double x = xs[i - 1] + (target - y0) * (xs[i] - xs[i - 1]) / (y1 - y0);
            return {x, (y1 - y0) / (xs[i] - xs[i - 1])};
        }
    }
    return {};
}

std::pair<double, double> linfit(const std::vector<double>& xs, const std::vector<double>& ys) {
    std::size_t n = xs.size();
    if (n < 2) return {0.0, ys.empty() ? 0.0 : ys[0]};
    double sx = 0, sy = 0;
    for (double x : xs) sx += x;
    for (double y : ys) sy += y;
    double mx = sx / static_cast<double>(n), my = sy / static_cast<double>(n);
    double sxx = 0;
    for (double x : xs) sxx += std::pow(x - mx, 2.0);
    if (sxx == 0) return {0.0, my};
    double sxy = 0;
    for (std::size_t i = 0; i < n && i < ys.size(); ++i) sxy += (xs[i] - mx) * (ys[i] - my);
    double k = sxy / sxx;
    return {k, my - k * mx};
}

Json stats(const std::vector<double>& v) {
    Json o = Json::object();
    Stats s = stats_v(v);
    o["n"] = static_cast<long long>(s.n);
    if (v.empty()) {
        o["min"] = Json();
        o["mean"] = Json();
        o["max"] = Json();
        o["std"] = Json();
        return o;
    }
    o["min"] = s.min;
    o["mean"] = s.mean;
    o["max"] = s.max;
    o["std"] = s.std;
    return o;
}

double tx_cycle_s(int pattern, int speed, int length, int gap, bool sync, const Bytes& user) {
    static const double RATE[] = {480e6, 12e6, 1.5e6, 12e6};
    double rate = RATE[speed & 3];
    auto pkt = usb::tx_packet(pattern, length, user);
    double nbits = pkt ? static_cast<double>(usb::line_bits(*pkt, speed == 0, sync).size())
                       : static_cast<double>(std::max(1, length) * 8);
    return nbits / rate + (gap + 4) * TICK;
}

double nominal_hs_mV(double code, int loads) { return 17.78 / 1200 * code * 45.0 / loads; }

std::optional<std::vector<Bytes>> expected_packets(Session& s, const Json& expect) {
    if (expect.is_null()) return std::nullopt;
    if (expect.is_string()) {
        const std::string& e = expect.as_string();
        if (e == "test_packet") return std::vector<Bytes>{usb::test_packet()};
        if (e == "tx_shadow") {
            const Bytes& buf = s.driver_as<TxDriver>("TX").user_buffer;
            if (buf.empty()) return std::nullopt;
            return std::vector<Bytes>{buf};
        }
        if (e.rfind("prbs7:", 0) == 0) return std::vector<Bytes>{usb::prbs7_packet(std::stoul(e.substr(6)))};
        throw std::invalid_argument("expect: test_packet | tx_shadow | prbs7:N | list of hex strings");
    }
    std::vector<Bytes> out;
    for (const auto& e : expect.as_array()) out.push_back(from_hex(e.as_string()));
    if (out.empty()) return std::nullopt;   // Python: an empty list is falsy at the compare
    return out;
}

// ====================================================================== TX
ResultPtr tx_preset(Session& s, const Json& args) {
    Args a(args, "tx_preset");
    std::string name = a.s("name", "");
    a.check();
    if (name.empty()) throw ArgumentError("tx_preset() missing 1 required positional argument: 'name'");
    auto& tx = s.tx();
    auto r = s.new_result("T7", "TX preset " + name, "TX", kw({{"preset", name}}));
    tx.preset(name);
    Json regs = Json::object();
    for (const auto& [k, v] : tx.shadow()) regs[k] = u(v.value);
    r->derive("registers", regs);
    return r;
}

ResultPtr tx_dac(Session& s, const Json& args) {
    Args a(args, "tx_dac");
    auto code = a.od("code");
    auto amp = a.od("amp");
    bool expert = a.b("expert", false);
    a.check();
    auto& tx = s.tx();
    auto r = s.new_result("T3", "TX amplitude", "TX", kw({{"code", opt(code)}, {"amp", opt(amp)}, {"expert", expert}}));
    if (amp) tx.set_amp(static_cast<int>(*amp));
    if (code) {
        int lo = expert ? 0 : TxDriver::amp_code(0), hi = expert ? 4095 : TxDriver::amp_code(15);
        if (!(lo <= *code && *code <= hi))
            throw std::invalid_argument(fmt("DAC code %d outside %d..%d (expert=True unlocks 0..4095)",
                                            static_cast<int>(*code), lo, hi));
        tx.dac_override(static_cast<int>(*code));
    } else if (!amp) {
        tx.dac_override(std::nullopt);
    }
    auto v = tx.read({"TRIM_TX", "DAC"});
    std::uint32_t eff = v["DAC"] & 0x8000 ? v["DAC"] & 0xFFF : static_cast<std::uint32_t>(TxDriver::amp_code(v["TRIM_TX"] & 0xF));
    r->derive("override", static_cast<bool>(v["DAC"] & 0x8000));
    r->derive("dac_code", u(eff));
    r->derive("v_ctl_mV", eff * 0.5);
    r->derive("amplitude_pct", py_round(100.0 * eff / 1200, 1));
    return r;
}

ResultPtr tx_amp_steps(Session& s, const Json& args) {
    Args a(args, "tx_amp_steps");
    auto amps = a.ilist("amps", py_range(0, 16));
    double dwell = a.d("dwell", 0.5);
    bool start = a.b("start", true), measure = a.b("measure", true);
    std::string what = a.s("what", "amplitude");
    a.check();
    auto& tx = s.tx();
    auto r = s.new_result("T8", "TX_AMP steps (" + what + ")", "TX",
                          kw({{"amps", int_list(amps)}, {"dwell", dwell}, {"what", what}}),
                          {"tx_amp", "dac_code", "v_ctl_mV", "measured_mV"});
    std::uint32_t old = tx.get("TRIM_TX");
    if (start && !truthy(tx.status()["SEQ_BUSY"])) {
        tx.set("TERM", {{"HS_TERM_EN", 1}});
        tx.start("TEST_PACKET", "HS", true);
    }
    for (int amp : amps) {
        tx.set_amp(amp);
        s.clock().sleep(dwell);
        std::optional<double> m;
        if (!measure)
            m = std::nullopt;
        else if (what == "v_ctl")
            m = s.measure("tx.v_ctl", fmt("V_CTL at TX_AMP = %d (DMM)", amp), "mV");
        else
            m = s.measure("tx.amplitude", fmt("HS amplitude at TX_AMP = %d (scope at J2)", amp), "mV");
        int code = TxDriver::amp_code(amp);
        r->add({amp, code, code * 0.5, opt(m)});
    }
    tx.set_amp(static_cast<int>(old));
    std::vector<std::pair<double, double>> ms;
    for (const auto& row : r->rows)
        if (!row[3].is_null()) ms.emplace_back(row[1].as_double(), row[3].as_double());
    if (what == "v_ctl") {
        std::vector<double> dev;
        for (auto [c, v] : ms)
            if (c != 0.0) dev.push_back(100.0 * (v / (c * 0.5) - 1));
        std::optional<double> worst;
        if (!dev.empty()) worst = dev[argbest(dev, [](double x) { return std::fabs(x); }, true)];
        r->derive("v_ctl_worst_dev_pct", opt(worst));
        r->judge("tx.bias.v_ctl_table", worst);
        return r;
    }
    if (ms.size() >= 2) {
        std::vector<double> xs, ys;
        for (auto [c, v] : ms) {
            xs.push_back(c);
            ys.push_back(v);
        }
        auto [k, b] = linfit(xs, ys);
        r->derive("amp_mV_per_code", k);
        r->derive("amp_offset_mV", b);
        s.cal.set("tx.amp_mV_per_code", k, "T8");
    }
    return r;
}

// ====================================================================== RX
ResultPtr rx_counter_rates(Session& s, const Json& args) {
    Args a(args, "rx_counter_rates");
    double dwell = a.d("dwell", 1.0);
    a.check();
    auto& rx = s.rx();
    auto r = s.new_result("X8", "RX counter rates", "RX", kw({{"dwell", dwell}}));
    auto c0 = rx.counters();
    double t0 = s.clock().now();
    s.clock().sleep(dwell);
    auto c1 = rx.counters();
    double dt = s.clock().now() - t0;
    std::uint32_t sq = RxDriver::delta16(c1.first, c0.first), dc = RxDriver::delta16(c1.second, c0.second);
    r->derive("sq_count", u(sq));
    r->derive("dc_count", u(dc));
    r->derive("sq_per_s", sq / dt);
    r->derive("dc_per_s", dc / dt);
    if (sq / dt * 2 > 65535 / dt)
        r->note("more than 32768 events per interval: the 16-bit counter may have wrapped; shorten dwell");
    return r;
}

static ResultPtr threshold_sweep(Session& s, const std::string& kind, int start, int stop, int step, double dwell,
                                 std::optional<double> amplitude_mV, bool apply, int target_mV) {
    bool sq = kind == "sq";
    std::string func = sq ? "X9" : "X10", reg = sq ? "DAC_SQ" : "DAC_DC", ckey = sq ? "rx.sq_ratio" : "rx.dc_ratio",
                lkey = sq ? "rx.squelch.trip" : "rx.disc.trip";
    auto& rx = s.rx();
    auto r = s.new_result(func, sq ? "squelch sweep" : "disconnect sweep", "RX",
                          kw({{"start", start}, {"stop", stop}, {"step", step}, {"dwell", dwell}}),
                          {"code_mV", "count", "per_s"});
    std::uint32_t old = rx.get(reg);
    rx.set("CTRL", {{"RX_EN", 1}});
    if (!amplitude_mV)
        amplitude_mV = s.measure("line.hs_amplitude",
                                 "HS amplitude of the source at the RX input (scope, differential peak)", "mV");
    r->settings["amplitude_mV"] = opt(amplitude_mV);
    std::optional<int> last_hit, first_zero;
    for (int code : py_range(start, stop + 1, step)) {
        rx.write(reg, static_cast<std::uint32_t>(code), true);
        s.clock().sleep(0.002);
        auto c0 = rx.counters();
        s.clock().sleep(dwell);
        auto c1 = rx.counters();
        std::uint32_t n = sq ? RxDriver::delta16(c1.first, c0.first) : RxDriver::delta16(c1.second, c0.second);
        r->add({code, u(n), n / dwell});
        if (n > 0) {
            last_hit = code;
            first_zero.reset();
        } else if (last_hit && !first_zero) {
            first_zero = code;
        }
    }
    rx.write(reg, old, true);
    if (!last_hit) {
        r->note("no events counted: is a source sending HS packets on the line?");
        r->judge(lkey, std::nullopt);
        return r;
    }
    if (!first_zero) {
        r->note("still counting at the last code: the trip is above the sweep range "
                "(lower the amplitude, e.g. with the TX DAC override)");
        r->judge(lkey, std::nullopt);
        return r;
    }
    double trip_code = (*last_hit + *first_zero) / 2.0;
    r->derive("trip_code_mV", trip_code);
    if (!amplitude_mV || *amplitude_mV == 0.0) {
        r->note("no source amplitude: the trip code is found, the scale factor is not");
        r->judge(lkey, std::nullopt);
        return r;
    }
    double ratio = *amplitude_mV / trip_code;
    r->derive("ratio", ratio);
    r->derive("trip_at_code_mV", ratio * old);
    long target_code = std::lrint(std::nearbyint(target_mV / ratio));
    r->derive(fmt("code_for_%d_mV", target_mV), static_cast<long long>(target_code));
    s.cal.set(ckey, ratio, func);
    rx.calib()[ckey.substr(3)] = ratio;
    r->judge(lkey, ratio * old, fmt("trip at the current code %u", old));
    if (apply) {
        rx.write(reg, static_cast<std::uint32_t>(std::max(0L, std::min(4095L, target_code))), true);
        s.cal.set(sq ? "rx.v_sq_code" : "rx.v_disc_code", static_cast<long long>(target_code), func);
        r->note(fmt("%s set to %ld (%d mV trip)", reg.c_str(), target_code, target_mV));
    }
    return r;
}

ResultPtr squelch_sweep(Session& s, const Json& args) {
    Args a(args, "squelch_sweep");
    int start = a.i("start", 1000), stop = a.i("stop", 2000), step = a.i("step", 20);
    double dwell = a.d("dwell", 0.1);
    auto amp = a.od("amplitude_mV");
    bool apply = a.b("apply", false);
    int target = a.i("target_mV", 125);
    a.check();
    return threshold_sweep(s, "sq", start, stop, step, dwell, amp, apply, target);
}

ResultPtr disc_sweep(Session& s, const Json& args) {
    Args a(args, "disc_sweep");
    int start = a.i("start", 1000), stop = a.i("stop", 2400), step = a.i("step", 20);
    double dwell = a.d("dwell", 0.1);
    auto amp = a.od("amplitude_mV");
    bool apply = a.b("apply", false);
    int target = a.i("target_mV", 575);
    a.check();
    return threshold_sweep(s, "dc", start, stop, step, dwell, amp, apply, target);
}

static ResultPtr decode_into(Session& s, ResultPtr r, const std::vector<std::uint32_t>& words, const CaptureMeta& cm,
                             const Json& expect, const std::string& speed) {
    auto meta = to_meta(cm);
    auto res = speed == "HS" ? rxdecode::analyse(words, meta) : rxdecode::analyse_fsls(words, meta, speed);
    auto exp = expected_packets(s, expect);
    std::optional<rxdecode::Comparison> cmp;
    if (exp) cmp = rxdecode::compare(res, *exp);
    long long crc_err = 0;
    std::vector<double> ton, toff, rates;
    for (std::size_t i = 0; i < res.size(); ++i) {
        const auto& p = res[i];
        const rxdecode::CompareRow* m = cmp ? &cmp->packets[i] : nullptr;
        long long nb = p.bytes ? static_cast<long long>(p.bytes->size()) : 0;
        r->add({p.t_ns, p.pid ? Json(*p.pid) : Json(), p.status, nb, opt(p.t_on_ns), opt(p.t_off_ns),
                m ? Json(m->match) : Json(), m ? Json(m->bit_errors) : Json()});
        if (p.bytes && !p.bytes->empty() && p.status.find("error") != std::string::npos) ++crc_err;
        if (p.t_on_ns) ton.push_back(*p.t_on_ns);
        if (p.t_off_ns) toff.push_back(*p.t_off_ns);
        if (p.rate_mbps && *p.rate_mbps != 0.0) rates.push_back(*p.rate_mbps);
    }
    r->derive("packets", static_cast<long long>(res.size()));
    r->derive("crc_errors", crc_err);
    if (!ton.empty()) r->derive("t_on_ns", stats(ton));
    if (!toff.empty()) r->derive("t_off_ns", stats(toff));
    if (cmp) {
        r->derive("matched", cmp->found);
        r->derive("bit_errors", cmp->bit_errors);
    }
    if (speed == "HS") {
        r->derive("eye", rxdecode::digital_eye(words, meta).to_json());
        r->derive("interleave", rxdecode::interleave(words, meta).to_json());
    } else if (!rates.empty()) {
        r->derive("rate_mbps", stats(rates));
    }
    if (res.empty()) r->note("no packets in the capture");
    r->judge("rx.capture.crc_errors", res.empty() ? std::nullopt : std::optional<double>(static_cast<double>(crc_err)));
    r->words = words;
    r->meta = cm.to_json();
    return r;
}

ResultPtr rx_capture_decode(Session& s, const Json& args) {
    Args a(args, "rx_capture_decode");
    std::string trig = a.s("trig", "SQUELCH_FALL");
    int pre = a.i("pre", 64);
    Json expect = a.raw("expect", "test_packet");
    bool verify = a.b("verify", true);
    double timeout = a.d("timeout", 10.0);
    bool save_capture = a.b("save_capture", true);
    std::string speed = a.s("speed", "HS");
    a.check();
    auto& rx = s.rx();
    auto r = s.new_result("X4", "RX capture and decode", "RX",
                          kw({{"trig", trig}, {"pre", pre}, {"expect", expect}, {"speed", speed}}),
                          {"t_ns", "pid", "status", "n_bytes", "t_on_ns", "t_off_ns", "match", "bit_errors"});
    std::vector<std::uint32_t> words;
    CaptureMeta meta;
    try {
        std::tie(words, meta) = rx.capture(trig, pre, timeout, verify);
    } catch (const TriggerTimeout&) {
        r->note(fmt("no trigger (%s) within %.1f s: is a source sending?", trig.c_str(), timeout));
        r->derive("packets", 0);
        r->derive("crc_errors", Json());
        r->judge("rx.capture.crc_errors", std::nullopt);
        r->words.clear();
        r->meta = Json::object();
        return r;
    }
    if (save_capture && !s.outdir.empty()) {
        fs::create_directories(s.outdir);
        std::string path = (fs::path(s.outdir) / fmt("capture_%s_%zu.txt", s.serial.c_str(), s.results.size())).string();
        rxdecode::save(path, words,
                       {{"tap_m", std::to_string(meta.tap_m)},
                        {"tap_s", std::to_string(meta.tap_s)},
                        {"pre", std::to_string(pre)},
                        {"trig", trig},
                        {"speed", speed}});
        r->files.push_back(fs::path(path).filename().string());
        r->derive("capture_file", path);
    }
    return decode_into(s, r, words, meta, expect, speed);
}

ResultPtr rx_tap_sweep(Session& s, const Json& args) {
    Args a(args, "rx_tap_sweep");
    auto taps = a.ilist("taps", py_range(0, 16));
    Json expect = a.raw("expect", "test_packet");
    int pre = a.i("pre", 64);
    bool apply = a.b("apply", true);
    a.check();
    auto& rx = s.rx();
    auto r = s.new_result("X1T", "RX TAP_S sweep", "RX", kw({{"taps", int_list(taps)}}),
                          {"tap_s", "packets", "matched", "bit_errors", "crc_errors", "odd_fraction", "skew_ps"});
    std::uint32_t old = rx.get("TAP_S");
    auto exp = expected_packets(s, expect);
    for (int t : taps) {
        rx.write("TAP_S", static_cast<std::uint32_t>(t), true);
        auto [words, cm] = rx.capture("SQUELCH_FALL", pre, 10.0, false);
        auto meta = to_meta(cm);
        auto res = rxdecode::analyse(words, meta);
        Json found, bit_errors;
        if (exp) {
            auto c = rxdecode::compare(res, *exp);
            found = c.found;
            bit_errors = c.bit_errors;
        }
        auto il = rxdecode::interleave(words, meta);
        long long crc = 0;
        for (const auto& p : res)
            if (p.bytes && !p.bytes->empty() && p.status.find("error") != std::string::npos) ++crc;
        r->add({t, static_cast<long long>(res.size()), found, bit_errors, crc, opt(il.odd_fraction), opt(il.skew_ps)});
    }
    std::vector<const Json::Array*> ok;
    for (const auto& row : r->rows)
        if (truthy(row[1]) && row[4].as_int() == 0 && (row[3].is_null() || row[3].as_double() == 0.0) && !row[5].is_null())
            ok.push_back(&row);
    if (!ok.empty()) {
        const Json::Array* bestrow = ok[argbest(ok, [](const Json::Array* row) { return std::fabs((*row)[5].as_double() - 0.5); }, false)];
        int best = static_cast<int>((*bestrow)[0].as_int());
        r->derive("best_tap_s", best);
        for (const auto& row : r->rows)
            if (row[0].as_int() == best) {
                r->derive("odd_fraction_at_best", row[5]);
                break;
            }
        if (apply) {
            rx.write("TAP_S", static_cast<std::uint32_t>(best), true);
            s.cal.set("rx.tap_s", best, "X-1");
        } else {
            rx.write("TAP_S", old, true);
        }
    } else {
        rx.write("TAP_S", old, true);
        r->note("no error-free tap");
    }
    return r;
}

// ====================================================================== PLL
ResultPtr pll_vco_curve(Session& s, const Json& args) {
    Args a(args, "pll_vco_curve");
    int start = a.i("start", 0), stop = a.i("stop", 4095), step = a.i("step", 50);
    double ext_hz = a.d("ext_hz", 26e6);
    a.check();
    auto& pll = s.pll();
    auto r = s.new_result("P5", "VCO tuning curve", "PLL", kw({{"start", start}, {"stop", stop}, {"step", step}}),
                          {"v_dac", "v_tune", "f_hz"});
    std::uint32_t ctrl0 = pll.get("CTRL");
    std::uint32_t dac0 = pll.get("DAC");
    double fref = ref_hz((ctrl0 >> 2) & 3, ext_hz);
    pll.set("CTRL", {{"PLL_EN", 1}, {"OPEN_LOOP", 1}});
    for (int code : py_range(start, stop + 1, step)) {
        pll.write("DAC", static_cast<std::uint32_t>(code));
        s.clock().sleep(0.003);
        auto v = pll.read({"FCNT", "ADC"});
        r->add({code / 1000.0, v["ADC"] * 5.02 / 4096, 8.0 * v["FCNT"] * fref / 16384});
    }
    pll.write("DAC", dac0);
    pll.write("CTRL", regmap::rmw_base(regmap::reg(pll.rb(), "CTRL"), ctrl0));
    auto vt = r->column_d("v_tune"), f = r->column_d("f_hz");
    auto c = crossing(vt, f, F_HS);
    std::optional<double> kv;
    if (c.slope && *c.slope != 0.0) kv = *c.slope / 1e6;
    r->derive("v480_V", opt(c.x));
    r->derive("kvco_MHz_per_V", opt(kv));
    r->derive("f_min_MHz", *std::min_element(f.begin(), f.end()) / 1e6);
    r->derive("f_max_MHz", *std::max_element(f.begin(), f.end()) / 1e6);
    r->judge("pll.vco.v480", c.x);
    r->judge("pll.vco.kvco", kv);
    if (!c.x) {
        r->note("480 MHz not reached: the curve misses it; adjust C_P (pll_board.md 10.3)");
    } else {
        s.cal.set("pll.v480_V", *c.x, "P5");
        if (s.limits->at("pll.vco.v480").verdict(c.x) != PASS)
            r->note("480 MHz outside 2.6-3.5 V: change C_P (pll_board.md 10.3)");
    }
    return r;
}

static Json hist(const std::vector<double>& v, double width) {
    std::map<long long, long long> h;
    for (double x : v) h[static_cast<long long>(std::floor(x / width) * width)] += 1;
    Json o = Json::object();
    for (auto [k, n] : h) o[std::to_string(k)] = n;
    return o;
}

ResultPtr pll_lock_stats(Session& s, const Json& args) {
    Args a(args, "pll_lock_stats");
    int n = a.i("n", 50);
    double off_us = a.d("off_us", 100.0), settle_s = a.d("settle_s", 0.01);
    a.check();
    auto& pll = s.pll();
    auto r = s.new_result("P6", "PLL lock time statistics", "PLL", kw({{"n", n}, {"off_us", off_us}}),
                          {"k", "t_lock_us", "t_dld_us"});
    pll.set("CTRL", {{"OPEN_LOOP", 0}});
    for (int k = 0; k < n; ++k) {
        auto [tl, td] = pll.lock_cycle(off_us * 1e-6, settle_s);
        r->add({k, u(tl), u(td)});
    }
    std::vector<double> tl, td;
    for (double x : r->column_d("t_lock_us"))
        if (x != 0xFFFF) tl.push_back(x);
    for (double x : r->column_d("t_dld_us"))
        if (x != 0xFFFF) td.push_back(x);
    r->derive("lock_rate", n ? Json(static_cast<double>(tl.size()) / n) : Json());
    r->derive("t_lock", stats(tl));
    r->derive("t_dld", stats(td));
    r->derive("hist_t_lock", hist(tl, 2));
    std::optional<double> mn, mx;
    if (!tl.empty()) {
        mn = *std::min_element(tl.begin(), tl.end());
        mx = *std::max_element(tl.begin(), tl.end());
    }
    r->judge("pll.lock.t_lock", mn, "T_LOCK min");
    r->judge("pll.lock.t_lock", mx, "T_LOCK max");
    if (static_cast<int>(tl.size()) < n) r->note(fmt("%d of %d cycles did not lock", n - static_cast<int>(tl.size()), n));
    return r;
}

ResultPtr pll_reference_cases(Session& s, const Json& args) {
    Args a(args, "pll_reference_cases");
    double ext_hz = a.d("ext_hz", 26e6), settle_s = a.d("settle_s", 0.02);
    bool include_ext = a.b("include_ext", true);
    a.check();
    auto& pll = s.pll();
    auto r = s.new_result("P7", "PLL reference cases", "PLL", kw({{"ext_hz", ext_hz}}),
                          {"case", "refsrc", "refsel", "real26", "locked", "refsel_err", "fcnt", "f_MHz", "vtune_V"});
    std::uint32_t ctrl0 = pll.get("CTRL"), refsel0 = pll.get("REFSEL");
    struct Case {
        const char *name, *src, *sel;
        bool r26;
        const char* key;
    };
    std::vector<Case> cases = {{"24M", "OSC_24M", "REF_24M", false, "pll.lock.fcnt_24m"},
                               {"19M2", "OSC_19M2", "REF_19M2", false, "pll.lock.fcnt_19m2"}};
    if (include_ext) {
        cases.push_back({"26M", "SMA", "REF_26M", false, "pll.ref26.f_vco"});
        cases.push_back({"26M_REAL26", "SMA", "REF_26M", true, nullptr});
    }
    bool ext_ok = true;
    const auto& refsrc = regmap::field(regmap::reg(pll.rb(), "CTRL"), "REFSRC");
    for (const auto& c : cases) {
        std::string name = c.name, src = c.src;
        if (src == "SMA" && ext_ok && name == "26M")
            ext_ok = s.op->confirm("Connect a " + fmt_g(ext_hz / 1e6, 4) + " MHz reference to the PLL SMA input (J3)");
        if (src == "SMA" && !ext_ok) {
            r->note(name + " skipped: no external reference");
            continue;
        }
        pll.set("CTRL", {{"PLL_EN", 1}, {"OPEN_LOOP", 0}, {"REFSRC", src}});
        pll.set_refsel(c.sel, c.r26);
        pll.enable(false);
        s.clock().sleep(0.002);
        pll.enable(true);
        s.clock().sleep(settle_s);
        Json st = pll.status();
        double fref = ref_hz(regmap::code(refsrc, src), ext_hz);
        std::uint32_t fc = pll.get("FCNT");
        double f = 8.0 * fc * fref / 16384;
        double vt = pll.vtune_v();
        r->add({name, src, c.sel, static_cast<int>(c.r26), st["PLL_LOCK"], st["REFSEL_ERR"], u(fc), py_round(f / 1e6, 4),
                py_round(vt, 3)});
        if (name == "24M") {
            r->judge(c.key, static_cast<double>(fc));
            r->judge("pll.lock.vtune_24m", vt);
        } else if (name == "19M2") {
            r->judge(c.key, static_cast<double>(fc));
        } else if (name == "26M") {
            r->judge(c.key, f / 1e6);
            if (truthy(st["PLL_LOCK"]) || !truthy(st["REFSEL_ERR"])) {
                r->note(fmt("26 MHz without REAL26: lock = %d, refsel_err = %d (expected 0 / 1)",
                            static_cast<int>(st["PLL_LOCK"].as_int()), static_cast<int>(st["REFSEL_ERR"].as_int())));
                r->add_verdict("pll.ref26.no_lock", "no lock + refsel_err expected", st["PLL_LOCK"], "", FAIL, "0",
                               "pll_board.md 10.6");
            }
        } else if (name == "26M_REAL26" && !truthy(st["PLL_LOCK"])) {
            r->note("26 MHz with REAL26 did not lock");
            r->add_verdict("pll.ref26.real26_lock", "lock with REAL26", 0, "", FAIL, "1", "pll_board.md 10.6");
        }
    }
    pll.write("REFSEL", refsel0);
    pll.write("CTRL", regmap::rmw_base(regmap::reg(pll.rb(), "CTRL"), ctrl0));
    return r;
}

ResultPtr pll_phase_stats(Session& s, const Json& args) {
    Args a(args, "pll_phase_stats");
    int n = a.i("n", 50);
    double off_us = a.d("off_us", 100.0);
    a.check();
    auto& pll = s.pll();
    auto r = s.new_result("P8", "PLL restart phase statistics", "PLL", kw({{"n", n}}), {"k", "phase", "valid"});
    for (int k = 0; k < n; ++k) {
        pll.lock_cycle(off_us * 1e-6, 0.01);
        Json ph = pll.decode("PHASE");
        r->add({k, ph["PHASE"], ph["VALID"]});
    }
    std::uint32_t phe = pll.get("PH_ERR");
    std::map<long long, long long> h;
    long long valid = 0;
    for (const auto& row : r->rows)
        if (truthy(row[2])) {
            h[row[1].as_int()] += 1;
            ++valid;
        }
    Json ho = Json::object();
    for (auto [k, c] : h) ho[std::to_string(k)] = c;
    r->derive("histogram", ho);
    r->derive("valid", valid);
    r->derive("ph_err", u(phe));
    r->judge("pll.phase.ph_err", static_cast<double>(phe));
    return r;
}

ResultPtr pll_stability(Session& s, const Json& args) {
    Args a(args, "pll_stability");
    double duration = a.d("duration", 60.0), interval = a.d("interval", 1.0), ext_hz = a.d("ext_hz", 26e6);
    a.check();
    auto& pll = s.pll();
    auto r = s.new_result("P9", "PLL frequency stability", "PLL", kw({{"duration", duration}, {"interval", interval}}),
                          {"t_s", "fcnt", "f_hz", "vtune_V"});
    double fref = pll.f_ref(ext_hz);
    double t0 = s.clock().now();
    while (s.clock().now() - t0 < duration) {
        auto v = pll.read({"FCNT", "ADC"});
        r->add({py_round(s.clock().now() - t0, 3), u(v["FCNT"]), 8.0 * v["FCNT"] * fref / 16384, v["ADC"] * 5.02 / 4096});
        s.clock().sleep(interval);
    }
    auto f = r->column_d("f_hz");
    Stats st = stats_v(f);
    auto [k, b] = linfit(r->column_d("t_s"), f);
    (void)b;
    if (f.empty()) throw std::invalid_argument("pll_stability: no samples (duration <= 0)");
    r->derive("f_mean_MHz", st.mean / 1e6);
    r->derive("f_std_ppm", st.std / F_HS * 1e6);
    r->derive("f_offset_ppm", (st.mean / F_HS - 1) * 1e6);
    r->derive("drift_ppm_per_min", k * 60 / F_HS * 1e6);
    r->note(fmt("FCNT resolution: %.0f ppm per count", 1e6 / 40960));
    return r;
}

// ====================================================================== CDR
static void cdr_free(CdrDriver& cdr) {
    cdr.set_txmode("IDLE");
    cdr.enable(true);
}

ResultPtr cdr_freq_cal(Session& s, const Json& args) {
    Args a(args, "cdr_freq_cal");
    double target = a.d("target", 480e6), tol_ppm = a.d("tol_ppm", 200.0);
    bool apply = a.b("apply", true);
    int max_iter = a.i("max_iter", 12);
    a.check();
    auto& cdr = s.cdr();
    auto r = s.new_result("D5", "CDR frequency calibration", "CDR", kw({{"target", target}, {"tol_ppm", tol_ppm}}),
                          {"iter", "va_mV", "f_hz", "ppm"});
    cdr_free(cdr);
    int va0 = static_cast<int>(cdr.get("DACA"));
    int va = va0;
    std::vector<std::pair<int, double>> pts;
    std::optional<std::pair<int, double>> done;
    for (int i = 0; i < max_iter; ++i) {
        cdr.set_va(va);
        double f = cdr.freq_hz();
        double ppm = (f / target - 1) * 1e6;
        r->add({i, va, f, py_round(ppm, 1)});
        pts.emplace_back(va, f);
        if (std::fabs(ppm) < tol_ppm) {
            done = std::make_pair(va, ppm);
            break;
        }
        if (pts.size() >= 2 && pts[pts.size() - 1].second != pts[pts.size() - 2].second) {
            auto [v1, f1] = pts[pts.size() - 2];
            auto [v2, f2] = pts[pts.size() - 1];
            va = static_cast<int>(std::nearbyint(v2 + (target - f2) * (v2 - v1) / (f2 - f1)));
        } else {
            va += f > target ? 200 : -200;
        }
        if (!(0 <= va && va <= 4095)) {
            r->note("V_A out of range: trim the coarse input (DAC B / CDR_V_IN_2) first");
            break;
        }
    }
    if (done) {
        r->derive("va_mV", done->first);
        r->derive("ppm", done->second);
        r->judge("cdr.cal.ppm", done->second);
        if (apply)
            s.cal.set("cdr.va_480_mV", done->first, "D5");
        else
            cdr.set_va(va0);
    } else {
        cdr.set_va(va0);
        r->judge("cdr.cal.ppm", std::nullopt);
        if (r->notes.empty()) r->note("no convergence");
    }
    return r;
}

ResultPtr cdr_tuning_curve(Session& s, const Json& args) {
    Args a(args, "cdr_tuning_curve");
    std::string what = a.s("what", "coarse");
    int start = a.i("start", 2000), stop = a.i("stop", 4000), step = a.i("step", 100);
    a.check();
    auto& cdr = s.cdr();
    bool coarse = what == "coarse";
    std::string reg = coarse ? "DACB" : "DACA";
    auto r = s.new_result("D6", "CDR tuning curve (" + what + ")", "CDR",
                          kw({{"what", what}, {"start", start}, {"stop", stop}, {"step", step}}),
                          {coarse ? "coarse_mV" : "va_mV", "f_Hz", "cdr_ch_out_V"});
    std::uint32_t ctrl0 = cdr.get("CTRL"), v0 = cdr.get(reg);
    cdr_free(cdr);
    if (coarse) cdr.set_coarse_source("DAC_B");
    for (int v : py_range(start, stop + 1, step)) {
        cdr.write(reg, static_cast<std::uint32_t>(v), true);
        s.clock().sleep(0.005);
        double f = cdr.freq_hz();
        r->add({v, py_round(f, 1), py_round(cdr.get("ADC") * 5.02 / 4096, 4)});
    }
    cdr.write(reg, v0);
    cdr.write("CTRL", regmap::rmw_base(regmap::reg(cdr.rb(), "CTRL"), ctrl0));
    std::vector<double> xs;
    for (double x : r->column_d(r->columns[0])) xs.push_back(x / 1000.0);
    auto fsv = r->column_d("f_Hz");
    auto c = crossing(xs, fsv, F_HS);
    auto [kfit, b] = linfit(xs, fsv);
    (void)b;
    double slope = (c.slope && *c.slope != 0.0 ? *c.slope : kfit) / 1e6;
    r->derive("v480_V", opt(c.x));
    r->derive("slope_MHz_per_V", slope);
    if (coarse) {
        r->judge("cdr.coarse.v480", c.x);
        r->judge("cdr.coarse.slope", slope);
    } else {
        r->judge("cdr.va.slope", slope);
    }
    return r;
}

ResultPtr cdr_packet_test(Session& s, const Json& args) {
    Args a(args, "cdr_packet_test");
    int length = a.i("length", 32), gap = a.i("gap", 15);
    double duration = a.d("duration", 2.0);
    Json detune = a.raw("detune_pct", Json(Json::Array{0.0, -0.5, 0.5}));
    a.check();
    auto& cdr = s.cdr();
    auto r = s.new_result("D7", "CDR packet lock test", "CDR",
                          kw({{"length", length}, {"gap", gap}, {"duration", duration}, {"detune_pct", detune}}),
                          {"detune_pct", "va_mV", "txpkt", "rxpkt", "rxok", "missing", "lost_mean", "lostmax", "lostmin"});
    int va0 = static_cast<int>(cdr.get("DACA"));
    cdr.enable(true);
    cdr.set_data_source("fpga");
    for (const auto& dj : detune.as_array()) {
        double d = dj.as_double();
        int va = static_cast<int>(std::nearbyint(va0 * (1 + d / 100.0)));
        cdr.set_va(va);
        cdr.set_txmode("HS_PACKETS", length, gap);
        s.clock().sleep(0.05);
        cdr.set_txmode("IDLE");
        s.clock().sleep(0.01);
        cdr.clear();
        cdr.set_txmode("HS_PACKETS");
        s.clock().sleep(duration);
        cdr.set_txmode("IDLE");
        s.clock().sleep(0.01);
        auto k = cdr.counters();
        long long n = std::max<long long>(k["rxpkt"], 1);
        r->add({dj, va, u(k["txpkt"]), u(k["rxpkt"]), u(k["rxok"]),
                static_cast<long long>(k["txpkt"]) - static_cast<long long>(k["rxok"]),
                py_round(static_cast<double>(k["losts"]) / static_cast<double>(n), 2), u(k["lostmax"]), u(k["lostmin"])});
    }
    cdr.set_va(va0);
    auto miss = r->column_d("missing"), lm = r->column_d("lostmax");
    if (miss.empty()) throw std::invalid_argument("max() arg is an empty sequence");
    double mmax = *std::max_element(miss.begin(), miss.end()), lmax = *std::max_element(lm.begin(), lm.end());
    r->derive("missing_max", num_int(mmax));
    r->derive("lostmax", num_int(lmax));
    r->judge("cdr.packets.missing", mmax);
    r->judge("cdr.packets.sync_lost", lmax);
    return r;
}

ResultPtr cdr_ber(Session& s, const Json& args) {
    Args a(args, "cdr_ber");
    double duration = a.d("duration", 60.0);
    std::string mode = a.s("mode", "PRBS7");
    a.check();
    auto& cdr = s.cdr();
    auto r = s.new_result("D8", "CDR BER test", "CDR", kw({{"duration", duration}, {"mode", mode}}));
    cdr.enable(true);
    cdr.set_data_source("fpga");
    cdr.set_txmode(mode);
    s.clock().sleep(0.01);
    cdr.clear();
    s.clock().sleep(duration);
    auto k = cdr.counters();
    Ber b = CdrDriver::ber(k["pbits"], k["perr"]);
    Json sync = cdr.status()["PRBS_SYNC"];
    cdr.set_txmode("IDLE");
    r->derive("bits", num_int(b.bits));
    r->derive("errors", b.errors);
    r->derive("ber", opt(b.ber));
    r->derive("ber_95_upper", opt(b.upper95));
    r->derive("prbs_sync", sync);
    r->judge("cdr.ber.errors", b.bits != 0.0 ? std::optional<double>(b.errors) : std::nullopt);
    if (duration < 60) r->note("shorter than the 60 s of cdr_board.md 10.6");
    if (b.bits == 0.0) r->note("no PRBS bits checked: CDR not locked?");
    return r;
}

ResultPtr cdr_bathtub(Session& s, const Json& args) {
    Args a(args, "cdr_bathtub");
    double dwell = a.d("dwell", 0.5);
    auto taps = a.ilist("taps", py_range(0, 32));
    bool apply = a.b("apply", true);
    a.check();
    auto& cdr = s.cdr();
    auto r = s.new_result("D9", "CDR bathtub", "CDR", kw({{"dwell", dwell}}), {"tap", "ps", "bits", "errors", "ber"});
    std::uint32_t idly0 = cdr.get("IDLY");
    cdr.enable(true);
    cdr.set_data_source("fpga");
    cdr.set_txmode("PRBS7");
    for (int t : taps) {
        cdr.set_idly(t);
        s.clock().sleep(0.002);
        cdr.clear();
        s.clock().sleep(dwell);
        auto k = cdr.counters();
        Ber b = CdrDriver::ber(k["pbits"], k["perr"]);
        r->add({t, t * 78.125, num_int(b.bits), b.errors, opt(b.ber)});
    }
    cdr.set_txmode("IDLE");
    std::optional<int> best;
    std::vector<int> run, cur;
    for (const auto& row : r->rows) {
        if (truthy(row[2]) && row[3].as_double() == 0.0) {
            cur.push_back(static_cast<int>(row[0].as_int()));
            if (cur.size() > run.size()) run = cur;
        } else {
            cur.clear();
        }
    }
    if (!run.empty()) {
        best = run[run.size() / 2];
        r->derive("eye_taps", Json(Json::Array{run.front(), run.back()}));
        r->derive("eye_width_ps", static_cast<double>(run.size()) * 78.125);
        r->derive("centre_tap", *best);
    } else {
        std::vector<std::pair<double, int>> bers;
        for (const auto& row : r->rows)
            bers.emplace_back(row[4].is_null() ? 1.0 : row[4].as_double(), static_cast<int>(row[0].as_int()));
        if (!bers.empty()) best = std::min_element(bers.begin(), bers.end())->second;
        r->note("no error-free tap; best tap by BER");
        r->derive("centre_tap", best ? Json(*best) : Json());
    }
    if (apply && best) {
        cdr.set_idly(*best);
        s.cal.set("cdr.idly_centre", *best, "D9");
    } else {
        cdr.set_idly(static_cast<int>(idly0));
    }
    return r;
}

// D10 external data [M]: the operator sets a PRBS7 source at J(SMA) to each (rate offset,
// jitter) point; per point: f(CLK_RX), CDR_CH_OUT, RX alive / PRBS sync and the BER over
// `dwell` s. The jitter-tolerance table is the largest error-free jitter per offset.
// Added in S5 directly in C++ (no prototype counterpart, so no golden scenario).
ResultPtr cdr_ext_data(Session& s, const Json& args) {
    Args a(args, "cdr_ext_data");
    Json points = a.raw("points", Json::parse("[[0, 0], [-200, 0], [200, 0], [0, 0.2], [0, 0.4]]"));
    double dwell = a.d("dwell", 5.0);
    double settle = a.d("settle", 0.2);
    a.check();
    if (!points.is_array() || points.size() == 0) throw ArgumentError("cdr_ext_data(): points must be a list of [offset_ppm, jitter_UIpp]");
    auto& cdr = s.cdr();
    auto r = s.new_result("D10", "CDR external data", "CDR", kw({{"points", points}, {"dwell", dwell}}),
                          {"offset_ppm", "jitter_UIpp", "f_clk_rx_MHz", "clk_rx_ppm", "cdr_ch_out_V", "rx_alive", "prbs_sync", "bits",
                           "errors", "ber", "ber_95_upper"});
    cdr.enable(true);
    cdr.set_data_source("sma");
    std::map<double, std::optional<double>> jtol;   // offset -> largest error-free jitter
    int skipped = 0;
    for (std::size_t i = 0; i < points.size(); ++i) {
        const Json& p = points[i];
        if (!p.is_array() || p.size() != 2) throw ArgumentError("cdr_ext_data(): each point is [offset_ppm, jitter_UIpp]");
        double off = p[0].as_double(), jit = p[1].as_double();
        if (!s.op->confirm(fmt("D10: set the generator at the CDR SMA input to PRBS7, 480 Mb/s %+.0f ppm, jitter %.2f UIpp", off, jit))) {
            ++skipped;
            continue;
        }
        s.clock().sleep(settle);
        cdr.clear();
        s.clock().sleep(dwell);
        auto k = cdr.counters();
        Ber b = CdrDriver::ber(k["pbits"], k["perr"]);
        Json st = cdr.status();
        double f = cdr.freq_hz();
        double ch = cdr.read({"ADC"})["ADC"] * ADC_V;
        r->add({off, jit, py_round(f / 1e6, 4), py_round((f / 480e6 - 1) * 1e6, 1), py_round(ch, 3), st["RX_ALIVE"], st["PRBS_SYNC"],
                num_int(b.bits), b.errors, opt(b.ber), opt(b.upper95)});
        auto& best = jtol[off];   // the entry exists from the first point of this offset on
        if (b.bits > 0 && b.errors == 0 && (!best || jit > *best)) best = jit;
    }
    cdr.set_data_source("fpga");
    Json::Array table;
    for (const auto& [off, j] : jtol) table.push_back(Json(Json::Array{off, j ? Json(*j) : Json()}));
    r->derive("jitter_tolerance", Json(std::move(table)));
    if (skipped) r->note(fmt("%d point(s) skipped by the operator", skipped));
    auto bits = r->column_d("bits");
    if (r->rows.empty()) r->note("no point measured");
    else if (std::all_of(bits.begin(), bits.end(), [](double x) { return x == 0.0; }))
        r->note("no PRBS bits checked at any point: no signal at the SMA input, or not PRBS7?");
    return r;
}

// ====================================================================== cross-block (cross.py)
static TxDriver& tx_running(Session& s, const std::string& pattern = "TEST_PACKET", int gap = 256,
                            std::optional<int> amp = std::nullopt, bool term = true) {
    auto& tx = s.tx();
    tx.set({RegSetting("CTRL", FieldValues{{"DRV_DIS", 0}, {"SYNC_DIS", 0}}),
            RegSetting("TERM", FieldValues{{"HS_TERM_EN", static_cast<int>(term)}, {"DP_PULLUP_EN", 0}})});
    if (amp) tx.set_amp(*amp);
    tx.start(pattern, "HS", true, std::nullopt, static_cast<std::uint32_t>(gap));
    return tx;
}

static Json round_mean(const Json& d, const char* key) {
    const Json* v = d.find(key);
    if (!v) return Json();
    return py_round((*v)["mean"].as_double(), 2);
}

ResultPtr loopback(Session& s, const Json& args) {
    Args a(args, "loopback");
    auto amps = a.ilist("amps", {8});
    auto taps = a.ilist("taps", py_range(0, 16));
    int pre = a.i("pre", 64);
    bool tap_sweep = a.b("tap_sweep", true);
    a.check();
    auto r = s.new_result("X-1", "TX -> line -> RX loopback", std::nullopt, kw({{"amps", int_list(amps)}}),
                          {"tx_amp", "packets", "matched", "bit_errors", "crc_errors", "t_on_ns", "t_off_ns", "odd_fraction"});
    auto& tx0 = tx_running(s);
    std::uint32_t amp0 = tx0.get("TRIM_TX");
    std::vector<ResultPtr> sub;
    for (int amp : amps) {
        s.tx().set_amp(amp);
        auto c = rx_capture_decode(s, kw({{"pre", pre}, {"expect", "test_packet"}, {"save_capture", true}}));
        sub.push_back(c);
        const Json& d = c->derived;
        Json crc = dget(d, "crc_errors");
        r->add({amp, d["packets"], dget(d, "matched"), dget(d, "bit_errors"), truthy(crc) ? crc : Json(0),
                round_mean(d, "t_on_ns"), round_mean(d, "t_off_ns"),
                d.find("interleave") ? dget(d["interleave"], "odd_fraction") : Json()});
    }
    if (tap_sweep) {
        auto t = rx_tap_sweep(s, kw({{"taps", int_list(taps)}, {"pre", pre}}));
        sub.push_back(t);
        r->derive("best_tap_s", dget(t->derived, "best_tap_s"));
    }
    auto& tx = s.tx();
    tx.set_amp(static_cast<int>(amp0));
    tx.stop();
    long long crc = 0;
    bool any = false;
    for (const auto& row : r->rows) {
        crc += row[4].as_int();
        any |= truthy(row[1]);
    }
    r->derive("crc_errors", crc);
    r->judge("rx.capture.crc_errors", any ? std::optional<double>(static_cast<double>(crc)) : std::nullopt);
    r->sub = sub;
    return r;
}

ResultPtr squelch_matrix(Session& s, const Json& args) {
    Args a(args, "squelch_matrix");
    auto codes = a.ilist("codes", {150, 187, 225});
    auto vsq = a.ilist("vsq", {800, 2600, 25});
    double dwell = a.d("dwell", 0.05);
    bool disc = a.b("disc", true);
    auto vdisc = a.ilist("vdisc", {800, 2400, 25});
    bool apply = a.b("apply", false);
    a.check();
    auto r = s.new_result("X-2", "squelch / disconnect calibration matrix", std::nullopt,
                          kw({{"codes", int_list(codes)}, {"vsq", int_list(vsq)}, {"vdisc", int_list(vdisc)}, {"dwell", dwell}}),
                          {"kind", "tx_dac_code", "amplitude_mV", "trip_code", "ratio"});
    tx_running(s);
    std::vector<double> ratios;
    for (int code : codes) {
        auto& tx = s.tx();
        tx.dac_override(code);
        tx.set("TERM", {{"HS_TERM_EN", 1}});
        auto amp = s.measure("line.hs_amplitude", fmt("HS amplitude at the RX input, TX DAC code %d", code), "mV");
        if (!amp) {
            amp = nominal_hs_mV(code);
            r->note(fmt("code %d: nominal amplitude %.0f mV used (no measurement)", code, *amp));
        }
        auto sw = squelch_sweep(s, kw({{"start", vsq.at(0)}, {"stop", vsq.at(1)}, {"step", vsq.at(2)}, {"dwell", dwell},
                                       {"amplitude_mV", *amp}}));
        Json tc = dget(sw->derived, "trip_code_mV"), ratio = dget(sw->derived, "ratio");
        r->add({"squelch", code, py_round(*amp, 1), tc, ratio});
        if (truthy(ratio)) ratios.push_back(ratio.as_double());
    }
    if (!ratios.empty()) {
        double sum = 0;
        for (double x : ratios) sum += x;
        double k = sum / static_cast<double>(ratios.size());
        r->derive("sq_ratio", k);
        r->derive("sq_ratio_spread", *std::max_element(ratios.begin(), ratios.end()) -
                                         *std::min_element(ratios.begin(), ratios.end()));
        auto& rx = s.rx();
        std::uint32_t code_now = rx.get("DAC_SQ");
        s.cal.set("rx.sq_ratio", k, "X-2");
        r->judge("rx.squelch.trip", k * code_now, fmt("squelch trip at V_SQ = %u", code_now));
        if (apply) {
            auto c = static_cast<std::uint32_t>(std::nearbyint(125 / k));
            rx.write("DAC_SQ", c, true);
            s.cal.set("rx.v_sq_code", u(c), "X-2");
        }
    }
    if (disc) {
        auto& tx = s.tx();
        tx.dac_override(std::nullopt);
        tx.set("TERM", {{"HS_TERM_EN", 1}});
        auto amp = s.measure("line.hs_amplitude", "HS amplitude at the RX input, one termination", "mV");
        if (!amp) amp = nominal_hs_mV(TxDriver::amp_code(static_cast<int>(tx.get("TRIM_TX"))));
        auto sw = disc_sweep(s, kw({{"start", vdisc.at(0)}, {"stop", vdisc.at(1)}, {"step", vdisc.at(2)}, {"dwell", dwell},
                                    {"amplitude_mV", *amp}}));
        Json tc = dget(sw->derived, "trip_code_mV"), ratio = dget(sw->derived, "ratio");
        r->add({"disconnect", Json(), py_round(*amp, 1), tc, ratio});
        if (truthy(ratio)) {
            r->derive("dc_ratio", ratio);
            auto& rx = s.rx();
            double trip = ratio.as_double() * rx.get("DAC_DC");
            std::uint32_t dc = rx.get("DAC_DC");
            r->judge("rx.disc.trip", trip, fmt("disconnect trip at V_DISC = %u", dc));
        }
    }
    auto& tx = s.tx();
    tx.dac_override(std::nullopt);
    tx.stop();
    return r;
}

ResultPtr tx_rx_cdr(Session& s, const Json& args) {
    Args a(args, "tx_rx_cdr");
    double duration = a.d("duration", 1.0);
    int gap = a.i("gap", 256);
    a.check();
    auto r = s.new_result("X-3", "TX -> RX -> CDR", std::nullopt, kw({{"duration", duration}, {"gap", gap}}));
    auto& tx = tx_running(s, "TEST_PACKET", gap);
    auto v = tx.read({"CTRL", "PATTERN", "LEN", "GAP"});
    double period = tx_cycle_s(static_cast<int>(v["PATTERN"] & 7), static_cast<int>((v["CTRL"] >> 2) & 3),
                               static_cast<int>(v["LEN"]), static_cast<int>(v["GAP"]));
    auto& cdr = s.cdr();
    std::uint32_t ctrl0 = cdr.get("CTRL");
    cdr.set_txmode("IDLE");
    cdr.enable(true);
    cdr.set_data_source("rx");
    s.clock().sleep(0.05);
    cdr.clear();
    double t0 = s.clock().now();
    s.clock().sleep(duration);
    auto k = cdr.counters(false);
    double dt = s.clock().now() - t0;
    double expected = dt / period;
    double n = std::max<double>(k["rxpkt"], 1);
    r->derive("tx_period_us", period * 1e6);
    r->derive("expected_packets", static_cast<long long>(std::nearbyint(expected)));
    r->derive("rxpkt", u(k["rxpkt"]));
    r->derive("rx_ratio", expected != 0.0 ? Json(k["rxpkt"] / expected) : Json());
    r->derive("lost_mean", k["losts"] / n);
    r->derive("lostmax", u(k["lostmax"]));
    r->derive("lostmin", u(k["lostmin"]));
    r->derive("clk_rx_ppm", cdr.ppm());
    if (!k["rxpkt"])
        r->note("no packets received: CDR not locked to the line?");
    else if (std::fabs(k["rxpkt"] / expected - 1) > 0.02)
        r->note("RXPKT differs from the TX rate by more than 2 % (the PC's time base is not exact)");
    r->judge("cdr.packets.sync_lost", k["rxpkt"] ? std::optional<double>(k["lostmax"]) : std::nullopt);
    cdr.write("CTRL", regmap::rmw_base(regmap::reg(cdr.rb(), "CTRL"), ctrl0));
    s.tx().stop();
    return r;
}

ResultPtr pll_cdr(Session& s, const Json& args) {
    Args a(args, "pll_cdr");
    auto refs = a.slist("refs", {"24M", "19M2"});
    auto steps = a.ilist("vtune_steps_mV", {-200, 0, 200});
    a.check();
    auto r = s.new_result("X-4", "PLL -> CDR coarse", std::nullopt,
                          kw({{"refs", str_list(refs)}, {"vtune_steps", int_list(steps)}}),
                          {"case", "pll_locked", "vtune_V", "cdr_f_hz", "cdr_ppm"});
    std::map<std::string, std::pair<std::string, std::string>> sel = {{"24M", {"OSC_24M", "REF_24M"}},
                                                                      {"19M2", {"OSC_19M2", "REF_19M2"}}};
    auto& pll = s.pll();
    std::uint32_t pctrl0 = pll.get("CTRL");
    std::uint32_t prefsel0 = pll.get("REFSEL");
    std::uint32_t pdac0 = pll.get("DAC");
    pll.set("CTRL", {{"PLL_EN", 1}, {"OPEN_LOOP", 0}, {"REFSRC", "OSC_24M"}});
    pll.set_refsel("REF_24M");
    s.clock().sleep(0.01);
    auto& cdr = s.cdr();
    std::uint32_t cctrl0 = cdr.get("CTRL");
    cdr.set_coarse_source("ext");
    auto cal = cdr_freq_cal(s, Json::object());
    r->derive("va_mV", dget(cal->derived, "va_mV"));
    r->judge("cdr.cal.ppm", optj(dget(cal->derived, "ppm")), "CLK_RX after D5 with the PLL as coarse source");
    for (const auto& ref : refs) {
        auto& p = s.pll();
        auto it = sel.find(ref);
        if (it == sel.end()) throw std::out_of_range(ref);
        p.set("CTRL", {{"REFSRC", it->second.first}, {"OPEN_LOOP", 0}});
        p.set_refsel(it->second.second);
        s.clock().sleep(0.01);
        Json st = p.status();
        double vt = p.vtune_v();
        double f = s.cdr().freq_hz();
        r->add({"ref " + ref, st["PLL_LOCK"], py_round(vt, 3), py_round(f, 1), py_round((f / 480e6 - 1) * 1e6, 1)});
    }
    std::optional<double> v480;
    std::vector<double> pv, pf;
    for (int d : steps) {
        auto& p = s.pll();
        if (!v480) {
            p.set("CTRL", {{"REFSRC", "OSC_24M"}, {"OPEN_LOOP", 0}});
            p.set_refsel("REF_24M");
            s.clock().sleep(0.01);
            v480 = p.vtune_v();
        }
        p.set_open_loop(true, static_cast<int>(std::nearbyint(*v480 * 1000 + d)));
        s.clock().sleep(0.005);
        double vt = p.vtune_v();
        double f = s.cdr().freq_hz();
        pv.push_back(vt);
        pf.push_back(f);
        r->add({fmt("vtune %+d mV", d), 0, py_round(vt, 3), py_round(f, 1), py_round((f / 480e6 - 1) * 1e6, 1)});
    }
    if (pv.size() >= 2) r->derive("tracking_MHz_per_V", linfit(pv, pf).first / 1e6);
    auto& p = s.pll();
    p.write("DAC", pdac0);
    p.write("REFSEL", prefsel0);
    p.write("CTRL", regmap::rmw_base(regmap::reg(p.rb(), "CTRL"), pctrl0));
    auto& c = s.cdr();
    c.write("CTRL", regmap::rmw_base(regmap::reg(c.rb(), "CTRL"), cctrl0));
    return r;
}

}  // namespace fn

// ====================================================================== general.py
static std::vector<const regmap::Register*> rw_registers(const regmap::Block& b) {
    std::vector<const regmap::Register*> out;
    for (const auto& r : b.registers)
        if (r.access == regmap::Access::RW) out.push_back(&r);
    return out;
}

Json save_profile(Session& s, const std::vector<std::string>& names, const std::string& path, const std::string& note) {
    Json prof = Json::object();
    prof["kind"] = "afeprofile";
    prof["version"] = 1;
    prof["board"] = s.serial;
    prof["t"] = now_iso();
    prof["note"] = note;
    Json blocks = Json::object();
    for (const auto& n : names) {
        auto& drv = s.block(n);
        auto regs = rw_registers(drv.rb());
        std::vector<std::string> rn;
        for (auto* r : regs) rn.emplace_back(r->name);
        auto vals = drv.read(rn);
        Json b = Json::object();
        for (auto* r : regs) b[std::string(r->name)] = u(regmap::rmw_base(*r, vals[std::string(r->name)]));
        blocks[n] = b;
    }
    prof["blocks"] = blocks;
    if (!path.empty()) prof.save(path, 1);
    return prof;
}

Json load_profile(const std::string& path) {
    Json p = Json::load(path);
    if (p.get_string("kind", "") != "afeprofile") throw std::invalid_argument(path + " is not an .afeprofile");
    return p;
}

Json diff_profile(Session& s, const Json& prof) {
    Json out = Json::object();
    for (const auto& [n, regs] : prof["blocks"].as_object()) {
        auto& drv = s.block(n);
        std::vector<std::string> names;
        for (const auto& kv : regs.as_object()) names.push_back(kv.first);
        auto cur = drv.read(names);
        Json d = Json::array();
        for (const auto& [name, v] : regs.as_object()) {
            const auto& r = regmap::reg(drv.rb(), name);
            auto want = static_cast<std::uint32_t>(v.as_int());
            if (r.readback(cur[name]) != r.readback(want)) d.push_back(Json(Json::Array{name, u(cur[name]), u(want)}));
        }
        out[n] = d;
    }
    return out;
}

Json apply_profile(Session& s, const Json& prof, const std::vector<std::string>& order) {
    Json changes = diff_profile(s, prof);
    std::vector<std::string> seq;
    for (const auto& b : order)
        if (changes.find(b)) seq.push_back(b);
    for (const auto& kv : changes.as_object())
        if (std::find(order.begin(), order.end(), kv.first) == order.end()) seq.push_back(kv.first);
    for (const auto& n : seq) {
        auto& drv = s.block(n);
        for (const auto& c : changes[n].as_array()) {
            const std::string& name = c[0].as_string();
            if (name == "CTRL" && n == "TX") continue;   // GO last
            drv.write(name, static_cast<std::uint32_t>(c[2].as_int()), true);
        }
        for (const auto& c : changes[n].as_array())
            if (c[0].as_string() == "CTRL" && n == "TX") {
                auto v = static_cast<std::uint32_t>(c[2].as_int());
                drv.write("CTRL", v & ~1u, true);
                drv.write("CTRL", v, true);
            }
    }
    return changes;
}

Json reset_check(Session& s, std::vector<std::string> names) {
    if (names.empty()) names = {s.current()};
    Json out = Json::object();
    for (const auto& n : names) {
        auto& drv = s.block(n);
        auto regs = rw_registers(drv.rb());
        std::vector<std::string> rn;
        for (auto* r : regs) rn.emplace_back(r->name);
        auto cur = drv.read(rn);
        Json d = Json::array();
        for (auto* r : regs) {
            std::string name(r->name);
            if (r->readback(cur[name]) != r->readback(r->reset))
                d.push_back(Json(Json::Array{name, u(cur[name]), u(r->readback(r->reset))}));
        }
        out[n] = d;
    }
    return out;
}

Json integrity_check(Session& s, const Json* reference, std::vector<std::string> names) {
    if (names.empty()) names = {s.current()};
    Json out = Json::object();
    for (const auto& n : names) {
        auto& drv = s.block(n);
        std::vector<std::pair<std::string, std::uint32_t>> ref;
        if (reference) {
            const Json* b = (*reference)["blocks"].find(n);
            if (b)
                for (const auto& [k, v] : b->as_object()) ref.emplace_back(k, static_cast<std::uint32_t>(v.as_int()));
        } else {
            for (const auto& [k, sh] : drv.shadow())
                if (regmap::reg(drv.rb(), k).access == regmap::Access::RW) ref.emplace_back(k, sh.value);
        }
        if (ref.empty()) {
            out[n] = Json();
            continue;
        }
        std::vector<std::string> rn;
        for (const auto& kv : ref) rn.push_back(kv.first);
        auto cur = drv.read(rn);
        Json d = Json::array();
        for (const auto& [k, v] : ref) {
            const auto& r = regmap::reg(drv.rb(), k);
            if (r.readback(cur[k]) != r.readback(v)) d.push_back(Json(Json::Array{k, u(cur[k]), u(v)}));
        }
        out[n] = d;
    }
    return out;
}

// ---------------------------------------------------------------- Q4 calibrated defaults
ResultPtr apply_calibration(Session& s, const std::vector<std::string>& blocks) {
    auto r = s.new_result("Q4", "calibrated defaults", std::nullopt, Json::object(), {"key", "block", "register", "value"});
    struct Item {
        const char *key, *block, *reg;
        double scale;   // DB value -> register value
    };
    static const Item items[] = {
        {"rx.v_sq_code", "RX", "DAC_SQ", 1},        {"rx.v_disc_code", "RX", "DAC_DC", 1}, {"rx.tap_s", "RX", "TAP_S", 1},
        {"pll.v480_V", "PLL", "VTUNE_SET", 1000},   {"cdr.va_480_mV", "CDR", "V_A", 1},    {"cdr.idly_centre", "CDR", "IDLY", 1},
    };
    int n = 0;
    for (const auto& blk : blocks) {
        for (const auto& it : items) {
            if (blk != it.block) continue;
            auto v = s.cal.get_double(it.key);
            if (!v) continue;
            long code = std::lrint(*v * it.scale);
            if (blk == "RX") {
                s.rx().write(it.reg, static_cast<std::uint32_t>(std::clamp(code, 0L, std::string(it.reg) == "TAP_S" ? 31L : 4095L)), true);
            } else if (blk == "PLL") {
                s.pll().set("DAC", {{"VTUNE_SET", static_cast<std::int64_t>(std::clamp(code, 0L, 4095L))}}, true);
            } else if (std::string(it.reg) == "V_A") {
                s.cdr().set_va(static_cast<int>(std::clamp(code, 0L, 4095L)));
            } else {
                s.cdr().set_idly(static_cast<int>(std::clamp(code, 0L, 31L)));
            }
            r->add({Json(it.key), Json(blk), Json(it.reg), Json(static_cast<long long>(code))});
            ++n;
        }
    }
    if (!n) r->note("no calibrated value for these blocks");
    r->derive("written", n);
    return r;
}

}  // namespace afe
