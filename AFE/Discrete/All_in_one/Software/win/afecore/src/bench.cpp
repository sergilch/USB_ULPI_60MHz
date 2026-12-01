// bench.cpp - bench.py and cable.py; see bench.hpp
#include "afe/bench.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <set>

#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#include <setupapi.h>
#include <devguid.h>
#pragma comment(lib, "setupapi.lib")
#endif

namespace afe {

namespace fs = std::filesystem;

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
Json round_mean(const Json& d, const char* key) {
    const Json* v = d.find(key);
    if (!v) return Json();
    return py_round((*v)["mean"].as_double(), 2);
}
}  // namespace

// ====================================================================== Bench
const std::vector<std::string>& Bench::roles() {
    static const std::vector<std::string> r = {"A", "B"};
    return r;
}

Bench::Bench(Session& a, Session& b, Json cab) {
    s_["A"] = &a;
    s_["B"] = &b;
    cable = Json::object();
    cable["name"] = "";
    cable["length_m"] = Json();
    cable["loss_db"] = Json();
    if (cab.is_object())
        for (const auto& [k, v] : cab.as_object()) cable[k] = v;
    for (const auto& role : roles()) {
        Session& s = *s_[role];
        s.role = role;
        s.bench = this;
        s.board_label = s.serial + " (" + role + ")";
        s.driver_as<TxDriver>("TX").before_start = [this, role](TxDriver&) { interlock(role); };
    }
}

Session& Bench::operator[](const std::string& role) {
    auto it = s_.find(role);
    if (it == s_.end()) throw std::out_of_range("role " + role);
    return *it->second;
}

bool Bench::tx_may_drive(const std::string& role) {
    auto& drv = (*this)[role].driver_as<TxDriver>("TX");
    auto it = drv.shadow().find("CTRL");
    if (it == drv.shadow().end()) return true;   // unknown: an earlier program may have left it running
    std::uint32_t v = it->second.value;
    const auto& ctrl = regmap::reg(drv.rb(), "CTRL");
    auto go = regmap::field(ctrl, "GO").get(v), rpt = regmap::field(ctrl, "RPT").get(v),
         dis = regmap::field(ctrl, "DRV_DIS").get(v);
    if (!go || dis) return false;
    if (!rpt && (*this)[role].clock().now() - it->second.t > SINGLE_S) return false;
    return true;
}

void Bench::interlock(const std::string& role) {
    std::string o = other(role);
    if (tx_may_drive(o)) {
        (*this)[o].tx().idle();
        events.push_back({(*this)[role].clock().now(), role, "idled TX of " + o});
    }
    if (tx_may_drive(o)) throw InterlockError("the TX of board " + o + " could not be idled");
}

void Bench::all_idle() {
    for (const auto& role : roles())
        if (tx_may_drive(role)) (*this)[role].tx().idle();
}

bool Bench::identify(const std::string& role, double seconds) {
    Session& s = (*this)[role];
    auto& tx = s.tx();
    tx.set("CTRL", {{"DRV_DIS", 1}});
    tx.start("TEST_PACKET", "HS", true, std::nullopt, 0xFFFF);
    bool ok = s.op->confirm("Board " + s.serial + ": does the TX LED (LD1) blink on the board you labelled " + role + "?");
    s.clock().sleep(std::min(seconds, 0.01));
    tx.idle();
    return ok;
}

// ====================================================================== C1 / C11
std::vector<PortInfo> list_ports() {
    std::vector<PortInfo> out;
#ifdef _WIN32
    HDEVINFO h = SetupDiGetClassDevsA(&GUID_DEVCLASS_PORTS, nullptr, nullptr, DIGCF_PRESENT);
    if (h == INVALID_HANDLE_VALUE) return out;
    SP_DEVINFO_DATA d{};
    d.cbSize = sizeof d;
    for (DWORD i = 0; SetupDiEnumDeviceInfo(h, i, &d); ++i) {
        PortInfo p;
        HKEY k = SetupDiOpenDevRegKey(h, &d, DICS_FLAG_GLOBAL, 0, DIREG_DEV, KEY_READ);
        if (k != INVALID_HANDLE_VALUE) {
            char name[64];
            DWORD n = sizeof name, type = 0;
            if (RegQueryValueExA(k, "PortName", nullptr, &type, reinterpret_cast<BYTE*>(name), &n) == ERROR_SUCCESS)
                p.device.assign(name, strnlen(name, sizeof name));
            RegCloseKey(k);
        }
        if (p.device.rfind("COM", 0) != 0) continue;
        char buf[512];
        if (SetupDiGetDeviceRegistryPropertyA(h, &d, SPDRP_FRIENDLYNAME, nullptr, reinterpret_cast<BYTE*>(buf), sizeof buf, nullptr))
            p.description = buf;
        if (SetupDiGetDeviceRegistryPropertyA(h, &d, SPDRP_LOCATION_PATHS, nullptr, reinterpret_cast<BYTE*>(buf), sizeof buf, nullptr))
            p.location = buf;   // first string of the multi-sz
        char id[512];
        if (SetupDiGetDeviceInstanceIdA(h, &d, id, sizeof id, nullptr)) {
            std::string s(id);
            auto vp = s.find("VID_"), pp = s.find("PID_");
            if (vp != std::string::npos) p.vid = static_cast<int>(std::strtol(s.substr(vp + 4, 4).c_str(), nullptr, 16));
            if (pp != std::string::npos) p.pid = static_cast<int>(std::strtol(s.substr(pp + 4, 4).c_str(), nullptr, 16));
            auto bs = s.rfind('\\');
            if (bs != std::string::npos && s.find('&', bs) == std::string::npos) p.serial = s.substr(bs + 1);
        }
        static const std::map<int, const char*> ADAPTERS = {{0x1A86, "CH340"}, {0x0403, "FTDI"}, {0x10C4, "CP210x"},
                                                           {0x067B, "PL2303"}};
        auto a = ADAPTERS.find(p.vid);
        p.adapter = p.vid ? (a != ADAPTERS.end() ? a->second : "?") : "-";
        out.push_back(p);
    }
    SetupDiDestroyDeviceInfoList(h);
#endif
    return out;
}

BoardMap::BoardMap(std::string p) : path(std::move(p)) {
    if (!path.empty() && fs::exists(path)) {
        Json d = Json::load(path);
        if (const Json* r = d.find("roles")) roles = *r;
    }
}

void BoardMap::assign(const std::string& role, const std::string& port, const std::string& location,
                      const std::string& serial) {
    if (role != "A" && role != "B") throw std::invalid_argument("role A or B");
    Json e = Json::object();
    e["port"] = port;
    e["location"] = location.empty() ? Json() : Json(location);
    e["serial"] = serial.empty() ? Json() : Json(serial);
    roles[role] = e;
    if (!path.empty()) {
        fs::path pp = fs::absolute(path);
        fs::create_directories(pp.parent_path());
        Json d = Json::object();
        d["roles"] = roles;
        d.save(path, 1);
    }
}

std::pair<std::map<std::string, std::string>, std::vector<std::string>> BoardMap::resolve(
    const std::vector<PortInfo>& ports) const {
    std::map<std::string, std::string> out;
    std::vector<std::string> warn;
    auto text = [](const Json& j) { return j.is_string() ? j.as_string() : std::string("None"); };
    std::vector<std::string> keys;
    for (const auto& kv : roles.as_object()) keys.push_back(kv.first);
    std::sort(keys.begin(), keys.end());
    for (const auto& role : keys) {
        const Json& d = roles[role];
        std::string loc = d.get_string("location", ""), port = d.get_string("port", "");
        const PortInfo* p = nullptr;
        if (!loc.empty())
            for (const auto& x : ports)
                if (!x.location.empty() && x.location == loc) p = &x;
        if (p) {
            if (p->device != port)
                warn.push_back("board " + role + ": the adapter at USB location " + loc + " is now " + p->device + " (was " +
                               text(dget(d, "port")) + ")");
            out[role] = p->device;
            continue;
        }
        const PortInfo* q = nullptr;
        for (const auto& x : ports)
            if (x.device == port) q = &x;
        if (q) {
            if (!loc.empty())
                warn.push_back("board " + role + ": " + port + " is at USB location " +
                               (q->location.empty() ? "None" : q->location) + ", not " + loc + ": adapter moved? identify the board");
            out[role] = port;
        } else {
            warn.push_back("board " + role + ": no adapter at USB location " + text(dget(d, "location")) + " / " +
                           text(dget(d, "port")));
        }
    }
    std::set<std::string> uniq;
    for (const auto& kv : out) uniq.insert(kv.second);
    if (uniq.size() < out.size()) warn.push_back("both roles map to the same port");
    return {out, warn};
}

// ====================================================================== emulated bench
emu::BoardParams EmulatedBench::default_a() {
    emu::BoardParams p;
    p.seed = 1;
    p.clk_ppm = 12.0;
    return p;
}
emu::BoardParams EmulatedBench::default_b() {
    emu::BoardParams p;
    p.seed = 2;
    p.clk_ppm = -25.0;
    return p;
}

static Json cable_json(const emu::Cable& c) {
    Json j = Json::object();
    j["name"] = c.name;
    j["length_m"] = c.length_m;
    j["loss_db"] = Json();
    return j;
}

EmulatedBench::EmulatedBench(emu::BoardParams pa, emu::BoardParams pb, emu::Cable cab, std::string outdir,
                             bool answer_manual)
    : clock(std::make_shared<VirtualClock>()),
      a(0, pa, "A"),
      b(0, pb, "B"),
      line(emu::connect(a, b, cab)),
      ta(a, 921600.0, 0.0, clock),
      tb(b, 921600.0, 0.0, clock),
      la(ta),
      lb(tb),
      op({{"A", &a}, {"B", &b}}, answer_manual),
      sa(la, op, "EMU-A", "A", outdir, std::string()),
      sb(lb, op, "EMU-B", "A", outdir, std::string()),
      bench(sa, sb, cable_json(cab)) {}

// ====================================================================== cable tests
namespace cable {

static const std::map<std::string, std::string> DIRS = {{"A", "A->B"}, {"B", "B->A"}};

struct Pair {
    Session &stx, &srx;
    std::string d;
};

static Pair pair_of(Bench& b, std::string tx) {
    std::transform(tx.begin(), tx.end(), tx.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    if (!DIRS.count(tx)) throw std::out_of_range(tx);
    return {b[tx], b[Bench::other(tx)], DIRS.at(tx)};
}

static ResultPtr result(Session& srx, const std::string& func, const std::string& title, const std::string& d,
                        Json settings = Json::object(), std::vector<std::string> columns = {}) {
    auto r = srx.new_result(func, title + ", " + d, std::nullopt, std::move(settings), std::move(columns));
    r->settings["direction"] = d;
    return r;
}

static TxDriver& hs_source(Session& s, const std::string& pattern = "TEST_PACKET", int gap = 256,
                           std::optional<int> length = std::nullopt, const Bytes* user = nullptr, bool term = true) {
    auto& tx = s.tx();
    tx.set({RegSetting("CTRL", FieldValues{{"DRV_DIS", 0}, {"SYNC_DIS", 0}}),
            RegSetting("TERM", FieldValues{{"HS_TERM_EN", static_cast<int>(term)}, {"DP_PULLUP_EN", 0}})});
    if (user) {
        tx.load_buffer(*user);
        length = static_cast<int>(user->size());
    }
    std::optional<std::uint32_t> len;
    if (length) len = static_cast<std::uint32_t>(*length);
    tx.start(pattern, "HS", true, len, static_cast<std::uint32_t>(gap));
    return tx;
}

static void listener(Session& s, bool term = true, bool fs_rx = false) {
    auto& tx = s.tx();
    tx.idle();
    tx.set("TERM", {{"HS_TERM_EN", static_cast<int>(term)}, {"DP_PULLUP_EN", 0}, {"FS_RX_EN", static_cast<int>(fs_rx)}});
}

static Json expect_of(const std::string& pattern, int length, const Bytes& user) {
    if (pattern == "TEST_PACKET") return "test_packet";
    if (pattern == "PRBS7") return "prbs7:" + std::to_string(length);
    return Json(Json::Array{to_hex(user)});
}

static Bytes bytes_arg(Args& a, const std::string& k, const Bytes& dflt) {
    Json v = a.raw(k);
    return v.is_null() ? dflt : from_hex(v.as_string());
}

// ---------------------------------------------------------------- Y1
ResultPtr hs_capture(Bench& b, const Json& args) {
    Args a(args, "hs_capture");
    std::string tx = a.s("tx", "A");
    auto patterns = a.slist("patterns", {"TEST_PACKET", "PRBS7", "USER"});
    int prbs_len = a.i("prbs_len", 48);
    Bytes dflt_user;
    for (int i = 1; i < 21; ++i) dflt_user.push_back(static_cast<std::uint8_t>(i));
    Bytes user = bytes_arg(a, "user", usb::data("DATA1", dflt_user));
    auto taps = a.ilist("taps", py_range(0, 16));
    bool near_end = a.b("near_end", true);
    int gap = a.i("gap", 256);
    a.check();
    auto [stx, srx, d] = pair_of(b, tx);
    auto r = result(srx, "Y1", "HS capture over the cable", d,
                    kw({{"patterns", str_list(patterns)}, {"prbs_len", prbs_len}, {"near_end", near_end}}),
                    {"pattern", "packets", "matched", "bit_errors", "crc_errors", "t_on_ns", "t_off_ns", "odd_fraction"});
    listener(srx, true);
    std::vector<ResultPtr> sub;
    long long bit_err = 0, crc = 0;
    for (const auto& p : patterns) {
        std::optional<int> n;
        if (p == "PRBS7") n = prbs_len;
        hs_source(stx, p, gap, n, p == "USER" ? &user : nullptr);
        if (p == "USER") srx.driver_as<TxDriver>("TX").user_buffer = user;
        auto c = fn::rx_capture_decode(srx, kw({{"expect", expect_of(p, n.value_or(0), user)}, {"save_capture", true}}));
        sub.push_back(c);
        const Json& dd = c->derived;
        Json ce = dget(dd, "crc_errors");
        r->add({p, dd["packets"], dget(dd, "matched"), dget(dd, "bit_errors"), truthy(ce) ? ce : Json(0),
                round_mean(dd, "t_on_ns"), round_mean(dd, "t_off_ns"),
                dd.find("interleave") ? dget(dd["interleave"], "odd_fraction") : Json()});
        Json be = dget(dd, "bit_errors");
        bit_err += truthy(be) ? be.as_int() : 0;
        crc += truthy(ce) ? ce.as_int() : 0;
    }
    hs_source(stx, "TEST_PACKET", gap);
    auto t = fn::rx_tap_sweep(srx, kw({{"taps", int_list(taps)}}));
    sub.push_back(t);
    r->derive("best_tap_s_far", dget(t->derived, "best_tap_s"));
    bool got = false;
    for (const auto& row : r->rows) got |= truthy(row[1]);
    r->derive("bit_errors", bit_err);
    r->judge("rx.capture.crc_errors", got ? std::optional<double>(static_cast<double>(crc)) : std::nullopt);
    r->judge("cable.bit_errors", got ? std::optional<double>(static_cast<double>(bit_err)) : std::nullopt);
    if (near_end) {
        auto x1 = fn::loopback(srx, kw({{"amps", Json(Json::Array{8})}, {"taps", int_list(taps)}}));
        sub.push_back(x1);
        r->derive("best_tap_s_near", dget(x1->derived, "best_tap_s"));
        if (!x1->rows.empty()) {
            auto near = x1->rows[0];
            r->add({"X-1 own loop", near[1], near[2], near[3], near[4], near[5], near[6], near[7]});
        }
    }
    b.all_idle();
    r->sub = sub;
    return r;
}

// ---------------------------------------------------------------- Y2 / Y8
static std::pair<CdrDriver*, std::uint32_t> cdr_on_line(Session& srx) {
    auto& cdr = srx.cdr();
    std::uint32_t ctrl0 = cdr.get("CTRL");
    cdr.set_txmode("IDLE");
    cdr.enable(true);
    cdr.set_data_source("rx");
    return {&cdr, ctrl0};
}

static double tx_period(TxDriver& tx) {
    auto v = tx.read({"CTRL", "PATTERN", "LEN", "GAP"});
    return fn::tx_cycle_s(static_cast<int>(v["PATTERN"] & 7), static_cast<int>((v["CTRL"] >> 2) & 3),
                          static_cast<int>(v["LEN"]), static_cast<int>(v["GAP"]));
}

static std::uint32_t cdr_ctrl_restore(CdrDriver& c, std::uint32_t ctrl0) {
    return regmap::rmw_base(regmap::reg(c.rb(), "CTRL"), ctrl0);
}

ResultPtr hs_cdr(Bench& b, const Json& args) {
    Args a(args, "hs_cdr");
    std::string tx = a.s("tx", "A");
    auto gaps = a.ilist("gaps", {256, 64, 15});
    double duration = a.d("duration", 10.0);
    a.check();
    auto [stx, srx, d] = pair_of(b, tx);
    auto r = result(srx, "Y2", "HS CDR over the cable", d, kw({{"gaps", int_list(gaps)}, {"duration", duration}}),
                    {"gap", "tx_period_us", "expected", "rxpkt", "rx_ratio", "lost_mean", "lostmax", "lostmin", "clk_rx_ppm"});
    listener(srx, true);
    std::vector<double> lost, ppms;
    CdrDriver* cdr = nullptr;
    std::uint32_t ctrl0 = 0;
    for (int g : gaps) {
        auto& t = hs_source(stx, "TEST_PACKET", g);
        double period = tx_period(t);
        if (!cdr) std::tie(cdr, ctrl0) = cdr_on_line(srx);
        cdr = &srx.cdr();
        srx.clock().sleep(0.05);
        cdr->clear();
        double t0 = srx.clock().now();
        srx.clock().sleep(duration);
        auto k = cdr->counters(false);
        double dt = srx.clock().now() - t0;
        double exp = dt / period;
        double n = std::max<double>(k["rxpkt"], 1);
        std::optional<double> ppm;
        if (k["rxpkt"]) ppm = cdr->ppm();
        r->add({g, py_round(period * 1e6, 4), static_cast<long long>(std::nearbyint(exp)), u(k["rxpkt"]),
                exp != 0.0 ? Json(py_round(k["rxpkt"] / exp, 4)) : Json(), py_round(k["losts"] / n, 2), u(k["lostmax"]),
                u(k["lostmin"]), ppm ? Json(py_round(*ppm, 1)) : Json()});
        if (k["rxpkt"]) {
            lost.push_back(k["lostmax"]);
            ppms.push_back(*ppm);
        }
    }
    auto& c = srx.cdr();
    c.write("CTRL", cdr_ctrl_restore(c, ctrl0));
    b.all_idle();
    if (lost.empty()) r->note("no packets received: is rx's CDR locked to the line (D5 calibration)?");
    std::optional<double> lmax, pworst;
    if (!lost.empty()) lmax = *std::max_element(lost.begin(), lost.end());
    if (!ppms.empty()) {
        std::size_t bi = 0;
        for (std::size_t i = 1; i < ppms.size(); ++i)
            if (std::fabs(ppms[i]) > std::fabs(ppms[bi])) bi = i;
        pworst = ppms[bi];
    }
    r->derive("lostmax", lmax ? Json(static_cast<long long>(*lmax)) : Json());
    r->derive("clk_rx_ppm", ppms.empty() ? Json() : fn::stats(ppms));
    r->judge("cdr.packets.sync_lost", lmax);
    r->judge("usb.hs.rate_ppm", pworst, "CLK_RX locked to the far TX");
    return r;
}

static Json clock_snapshot(Bench& b) {
    Json out = Json::object();
    for (const auto& role : Bench::roles()) {
        auto& pll = b[role].pll();
        Json e = Json::object();
        e["pll_lock"] = dget(pll.status(), "PLL_LOCK");
        e["pll_f_bit"] = py_round(pll.f_bit(26e6, true), 1);
        out[role] = e;
    }
    return out;
}

ResultPtr soak(Bench& b, const Json& args) {
    Args a(args, "soak");
    std::string tx = a.s("tx", "A");
    double duration = a.d("duration", 3600.0), interval = a.d("interval", 60.0);
    int gap = a.i("gap", 64);
    a.check();
    auto [stx, srx, d] = pair_of(b, tx);
    auto r = result(srx, "Y8", "long-run soak", d, kw({{"duration", duration}, {"interval", interval}, {"gap", gap}}),
                    {"t_s", "rxpkt", "rx_ratio", "lost_mean", "lostmax", "clk_rx_ppm"});
    Json ends = Json::object();
    ends["start"] = clock_snapshot(b);
    listener(srx, true);
    auto& t = hs_source(stx, "TEST_PACKET", gap);
    double period = tx_period(t);
    auto [cdr, ctrl0] = cdr_on_line(srx);
    srx.clock().sleep(0.05);
    cdr->clear();
    double t0 = srx.clock().now();
    std::uint32_t prev_rx = 0, prev_ls = 0;
    double t_prev = t0;
    long long worst = 0;
    while (srx.clock().now() - t0 < duration) {
        srx.clock().sleep(std::min(interval, duration - (srx.clock().now() - t0)));
        auto k = cdr->counters(false);
        double now = srx.clock().now();
        std::uint32_t n = (k["rxpkt"] - prev_rx) & 0xFFFFFF, ls = (k["losts"] - prev_ls) & 0xFFFFFF;
        double exp = (now - t_prev) / period;
        r->add({py_round(now - t0, 1), u(n), exp != 0.0 ? Json(py_round(n / exp, 4)) : Json(),
                py_round(ls / static_cast<double>(std::max<std::uint32_t>(n, 1)), 2), u(k["lostmax"]),
                n ? Json(py_round(cdr->ppm(), 1)) : Json()});
        worst = std::max<long long>(worst, k["lostmax"]);
        prev_rx = k["rxpkt"];
        prev_ls = k["losts"];
        t_prev = now;
    }
    auto& c = srx.cdr();
    c.write("CTRL", cdr_ctrl_restore(c, ctrl0));
    b.all_idle();
    ends["end"] = clock_snapshot(b);
    r->derive("clocks", ends);
    long long silent = 0;
    for (const auto& row : r->rows) silent += truthy(row[1]) ? 0 : 1;
    r->derive("silent_intervals", silent);
    if (silent) r->note(fmt("%lld interval(s) without packets", silent));
    r->judge("cdr.packets.sync_lost",
             static_cast<long long>(r->rows.size()) > silent ? std::optional<double>(static_cast<double>(worst)) : std::nullopt);
    return r;
}

// ---------------------------------------------------------------- Y3
ResultPtr squelch_far(Bench& b, const Json& args) {
    Args a(args, "squelch_far");
    std::string tx = a.s("tx", "A");
    auto codes = a.ilist("codes", {300, 375, 450});
    auto vsq = a.ilist("vsq", {800, 2600, 25});
    double dwell = a.d("dwell", 0.05);
    bool calibrate = a.b("calibrate", true);
    a.check();
    auto [stx, srx, d] = pair_of(b, tx);
    auto r = result(srx, "Y3", "squelch trip at the far end", d,
                    kw({{"codes", int_list(codes)}, {"vsq", int_list(vsq)}, {"dwell", dwell}}),
                    {"tx_dac_code", "nominal_mV", "measured_mV", "trip_code", "far_mV", "loss_db"});
    if (calibrate && !truthy(srx.cal.get("rx.sq_ratio"))) {
        stx.tx().set("TERM", {{"HS_TERM_EN", 0}});
        auto near = fn::squelch_matrix(srx, kw({{"vsq", int_list(vsq)}, {"dwell", dwell}, {"disc", false}}));
        r->sub = {near};
        r->derive("near_end_ratio", dget(near->derived, "sq_ratio"));
    }
    listener(srx, true);
    hs_source(stx);
    Json cal = srx.cal.get("rx.sq_ratio");
    if (!truthy(cal))
        r->note("no squelch calibration of board " + srx.role +
                " (X-2): the far-end level and the cable loss need it; trip codes only");
    std::vector<double> losses;
    for (int code : codes) {
        stx.tx().dac_override(code);
        double nominal = fn::nominal_hs_mV(code, 2);
        auto meas = srx.measure("line.hs_amplitude",
                                fmt("HS amplitude at board %s's input, TX DAC code %d on board %s", srx.role.c_str(), code,
                                    stx.role.c_str()),
                                "mV");
        Json old = srx.cal.get("rx.sq_ratio");
        auto x9 = fn::squelch_sweep(srx, kw({{"start", vsq.at(0)}, {"stop", vsq.at(1)}, {"step", vsq.at(2)}, {"dwell", dwell},
                                             {"amplitude_mV", opt(meas)}}));
        if (!old.is_null()) {
            srx.cal.set("rx.sq_ratio", old, "Y3 (kept)");
            srx.driver("RX").calib()["sq_ratio"] = old;
        }
        Json trip = dget(x9->derived, "trip_code_mV");
        std::optional<double> far, loss;
        if (truthy(cal) && truthy(trip)) far = cal.as_double() * trip.as_double();
        if (far && *far != 0.0) loss = 20 * std::log10(nominal / *far);
        if (loss) losses.push_back(*loss);
        r->add({code, py_round(nominal, 1), opt(meas), trip, far && *far != 0.0 ? Json(py_round(*far, 1)) : Json(),
                loss ? Json(py_round(*loss, 2)) : Json()});
    }
    stx.tx().dac_override(std::nullopt);
    b.all_idle();
    if (!losses.empty()) {
        double sum = 0;
        for (double x : losses) sum += x;
        double mean = py_round(sum / static_cast<double>(losses.size()), 2);
        r->derive("loss_db", mean);
        b.cable["loss_db"] = mean;
        r->judge("cable.loss_db", mean);
    } else {
        r->judge("cable.loss_db", std::nullopt);
    }
    return r;
}

// ---------------------------------------------------------------- Y4
static std::uint32_t dac_code(TxDriver& tx) {
    auto v = tx.read({"TRIM_TX", "DAC"});
    return v["DAC"] & 0x8000 ? v["DAC"] & 0xFFF : static_cast<std::uint32_t>(TxDriver::amp_code(v["TRIM_TX"] & 0xF));
}

static std::pair<std::uint32_t, std::uint32_t> count(Session& s, double dwell) {
    auto& rx = s.rx();
    auto c0 = rx.counters();
    s.clock().sleep(dwell);
    auto c1 = rx.counters();
    return {RxDriver::delta16(c1.first, c0.first), RxDriver::delta16(c1.second, c0.second)};
}

ResultPtr term_matrix(Bench& b, const Json& args) {
    Args a(args, "term_matrix");
    std::string tx = a.s("tx", "A");
    double dwell = a.d("dwell", 0.1), margin = a.d("margin", 0.1);
    a.check();
    auto [stx, srx, d] = pair_of(b, tx);
    auto r = result(srx, "Y4", "termination matrix", d, kw({{"dwell", dwell}, {"margin", margin}}),
                    {"term_tx", "term_rx", "level_mV", "rx_sq", "rx_dc", "tx_dc", "expect_rx_sq", "expect_rx_dc",
                     "expect_tx_dc", "match"});
    Json ld = dget(b.cable, "loss_db");
    double loss = truthy(ld) ? ld.as_double() : 0.0;
    auto& t = hs_source(stx);
    std::uint32_t code = dac_code(t);
    std::map<std::string, std::pair<double, double>> trips;
    for (Session* s : {&stx, &srx}) {
        auto& rx = s->rx();
        rx.set("CTRL", {{"RX_EN", 1}});
        trips[s->role] = rx.trips_mv();
    }
    long long mism = 0;
    for (int tt : {1, 0}) {
        for (int tr : {1, 0}) {
            stx.tx().set("TERM", {{"HS_TERM_EN", tt}});
            srx.tx().set("TERM", {{"HS_TERM_EN", tr}});
            int loads = tt + tr;
            double near = loads ? fn::nominal_hs_mV(code, loads) : 1000.0;
            double far = near * std::pow(10.0, -loss / 20);
            auto n_rx = count(srx, dwell);
            auto n_tx = count(stx, dwell);
            auto exp = [&](double level, double trip) -> Json {
                if (std::fabs(level - trip) < margin * trip) return Json();
                return level > trip;
            };
            Json e[3] = {exp(far, trips[srx.role].first), exp(far, trips[srx.role].second), exp(near, trips[stx.role].second)};
            bool got[3] = {n_rx.first > 0, n_rx.second > 0, n_tx.second > 0};
            bool ok = true;
            for (int i = 0; i < 3; ++i) ok = ok && (e[i].is_null() || e[i].as_bool() == got[i]);
            mism += ok ? 0 : 1;
            r->add({tt, tr, py_round(near, 1), u(n_rx.first), u(n_rx.second), u(n_tx.second), e[0], e[1], e[2], ok});
        }
    }
    stx.tx().set("TERM", {{"HS_TERM_EN", 1}});
    b.all_idle();
    srx.tx().set("TERM", {{"HS_TERM_EN", 1}});
    r->derive("mismatches", mism);
    r->derive("dac_code", u(code));
    r->judge("cable.term_mismatch", static_cast<double>(mism));
    return r;
}

// ---------------------------------------------------------------- Y5
ResultPtr attach(Bench& b, const Json& args) {
    Args a(args, "attach");
    std::string tx = a.s("tx", "A");
    bool ls = a.b("ls", true);
    int polls = a.i("polls", 50);
    double poll_s = a.d("poll_s", 0.002);
    a.check();
    auto [host, dev, d] = pair_of(b, tx);
    auto r = result(dev, "Y5", "FS / LS attach and line state", d, kw({{"ls", ls}}),
                    {"step", "expect", "rxdp", "rxdm", "rxrcv", "state", "ok", "ms"});
    b.all_idle();
    host.tx().set("TERM", {{"DP_PULLUP_EN", 0}, {"HS_TERM_EN", 0}, {"PD_EN0", 1}, {"PD_EN1", 1}, {"FS_RX_EN", 1}});
    dev.tx().set("TERM", {{"DP_PULLUP_EN", 0}, {"HS_TERM_EN", 0}, {"PD_EN0", 0}, {"PD_EN1", 0}});
    long long errors = 0;
    auto state = [](const Json& v) {
        auto dp = v["RXDP"].as_int(), dm = v["RXDM"].as_int();
        if (dp == 0 && dm == 0) return std::string("SE0");
        if (dp == 1 && dm == 0) return std::string("J (FS)");
        if (dp == 0 && dm == 1) return std::string("J (LS)");
        return std::string("SE1");
    };
    auto check = [&](const std::string& step, const std::string& want, bool wait = false) {
        auto& h = host.tx();
        double t0 = host.clock().now();
        Json v;
        for (int i = 0; i < (wait ? polls : 1); ++i) {
            v = h.status();
            if (state(v) == want) break;
            host.clock().sleep(poll_s);
        }
        double ms = (host.clock().now() - t0) * 1e3;
        bool ok = state(v) == want;
        errors += ok ? 0 : 1;
        r->add({step, want, v["RXDP"], v["RXDM"], v["RXRCV"], state(v), ok, py_round(ms, 2)});
        return ms;
    };
    check("detached", "SE0");
    double t0 = dev.clock().now();
    dev.tx().set("TERM", {{"DP_PULLUP_EN", 1}});
    double t_write = dev.clock().now();
    check("DP pull-up on (FS attach)", "J (FS)", true);
    double attach_ms = (host.clock().now() - t0) * 1e3;
    r->derive("write_ms", py_round((t_write - t0) * 1e3, 2));
    dev.tx().set("TERM", {{"DP_PULLUP_EN", 0}});
    check("DP pull-up off (detach)", "SE0", true);
    if (ls) {
        if (host.op->confirm("Fit the 1.5 k D- pull-up (D- to 3.3 V) on the fixture at board " + dev.role)) {
            check("1.5 k D- pull-up (LS attach)", "J (LS)", true);
            host.op->confirm("Remove the 1.5 k D- pull-up from the fixture at board " + dev.role);
            check("D- pull-up removed", "SE0", true);
        } else {
            r->note("LS attach skipped by the operator");
        }
    }
    host.tx().set("TERM", {{"PD_EN0", 0}, {"PD_EN1", 0}});
    r->derive("errors", errors);
    r->derive("attach_ms", py_round(attach_ms, 2));
    r->judge("cable.line_state_errors", static_cast<double>(errors));
    r->judge("cable.attach_ms", py_round(attach_ms, 2), "PC side: write to the device, polls of the host");
    return r;
}

// ---------------------------------------------------------------- Y6
ResultPtr fs_packets(Bench& b, const Json& args) {
    Args a(args, "fs_packets");
    std::string tx = a.s("tx", "A");
    std::string speed = a.s("speed", "FS");
    Bytes pkt = bytes_arg(a, "packet", usb::data("DATA0", Bytes{0x80, 0x06, 0x00, 0x01, 0x00, 0x00, 0x12, 0x00}));
    int gap = a.i("gap", 6000);
    a.check();
    auto [stx, srx, d] = pair_of(b, tx);
    auto r = result(srx, "Y6", speed + " packets over the cable", d,
                    kw({{"speed", speed}, {"packet", to_hex(pkt)}, {"gap", gap}}),
                    {"t_ns", "pid", "status", "n_bytes", "match", "rate_mbps"});
    listener(srx, false, true);
    auto& t = stx.tx();
    t.set({RegSetting("CTRL", FieldValues{{"DRV_DIS", 0}, {"SYNC_DIS", 0}}),
           RegSetting("TERM", FieldValues{{"HS_TERM_EN", 0}, {"DP_PULLUP_EN", 0}, {"FS_RX_EN", 1}})});
    t.load_buffer(pkt);
    t.start("USER", speed, true, static_cast<std::uint32_t>(pkt.size()), static_cast<std::uint32_t>(gap));
    srx.driver_as<TxDriver>("TX").user_buffer = pkt;
    auto c = fn::rx_capture_decode(srx, kw({{"trig", "RX_OUT_EDGE"}, {"expect", Json(Json::Array{to_hex(pkt)})}, {"speed", speed}}));
    for (const auto& row : c->rows) r->add({row[0], row[1], row[2], row[3], row[6], Json()});
    Json rates = dget(c->derived, "rate_mbps");
    double nominal = speed == "FS" ? 12.0 : speed == "LS" ? 1.5 : throw std::out_of_range(speed);
    std::optional<double> ppm;
    if (truthy(rates)) ppm = (rates["mean"].as_double() / nominal - 1) * 1e6;
    Json st = srx.tx().status();
    Json stat = Json::object();
    stat["RXDP"] = st["RXDP"];
    stat["RXDM"] = st["RXDM"];
    stat["RXRCV"] = st["RXRCV"];
    r->derive("rx_static", stat);
    r->derive("packets", c->derived["packets"]);
    r->derive("matched", dget(c->derived, "matched"));
    r->derive("bit_errors", dget(c->derived, "bit_errors"));
    r->derive("rate_ppm", ppm ? Json(py_round(*ppm, 1)) : Json());
    bool got = truthy(c->derived["packets"]);
    r->judge("rx.capture.crc_errors", got ? optj(c->derived["crc_errors"]) : std::nullopt);
    r->judge("cable.bit_errors", got ? optj(dget(c->derived, "bit_errors")) : std::nullopt);
    std::string ls = speed;
    std::transform(ls.begin(), ls.end(), ls.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    r->judge("usb." + ls + ".rate_ppm", ppm ? std::optional<double>(py_round(*ppm, 1)) : std::nullopt,
             "bit rate from the RX_OUT edges (rx's capture clock)");
    if (!got) r->note("no " + speed + " packets decoded");
    for (const auto& n : c->notes) r->note(n);
    b.all_idle();
    r->sub = {c};
    return r;
}

// ---------------------------------------------------------------- Y7
ResultPtr chirp(Bench& b, const Json& args) {
    Args a(args, "chirp");
    std::string tx = a.s("tx", "A");
    int pre = a.i("pre", 64);
    double timeout = a.d("timeout", 2.0);
    a.check();
    auto [host, dev, d] = pair_of(b, tx);
    auto r = result(host, "Y7", "device chirp", d, kw({{"pre", pre}}), {"quantity", "value", "unit"});
    b.all_idle();
    host.tx().set("TERM", {{"HS_TERM_EN", 1}, {"DP_PULLUP_EN", 0}, {"FS_RX_EN", 1}});
    auto* rx = &host.rx();
    rx->set("CTRL", {{"RX_EN", 1}});
    auto c0 = rx->counters();
    rx->arm("DISC_RISE", pre);
    dev.tx().preset("chirp_k");
    rx = &host.rx();
    if (!rx->wait_done(timeout)) {
        r->note(fmt("no DISC_RISE trigger at board %s within %.1f s", host.role.c_str(), timeout));
        r->judge("cable.chirp_k_us", std::nullopt);
        r->judge("usb.hs.vchirpk", std::nullopt);
        b.all_idle();
        return r;
    }
    std::uint32_t aw = rx->get("AW");
    std::uint32_t tap_m = rx->get("TAP_M"), tap_s = rx->get("TAP_S");
    auto words = host.link.dump(0, 1u << aw, false, 0, &rx->rb());
    auto c1 = rx->counters();
    auto st = rxdecode::streams(words, tap_s >= tap_m);
    const auto& x = st.x;
    std::optional<std::size_t> k0, k1;
    for (std::size_t i = 1; i < x.size(); ++i)
        if (x[i - 1] == 1 && x[i] == 0) {
            k0 = i;
            break;
        }
    std::optional<double> dur;
    std::string bound;
    if (k0) {
        for (std::size_t i = *k0; i < x.size(); ++i)
            if (x[i] == 1) {
                k1 = i;
                break;
            }
        std::size_t end = k1 ? *k1 : x.size();
        dur = static_cast<double>(end - *k0) * rxdecode::SAMPLE_NS / 1e3;
        bound = k1 ? "" : " (still K at the buffer end: lower bound)";
    } else {
        r->note("no K in the capture");
    }
    long long dc_sum = 0;
    for (auto v : st.dc) dc_sum += v;
    r->add({"chirp K seen" + bound, dur ? Json(py_round(*dur, 2)) : Json(), "us"});
    r->add({"DC_CNT at the host", u(RxDriver::delta16(c1.second, c0.second)), "events"});
    r->add({"DISC_A high in the capture", py_round(static_cast<double>(dc_sum) * rxdecode::SQ_NS / 1e3 / 2, 2), "us"});
    auto lvl = host.measure("usb.hs.vchirpk", "chirp K level at board " + host.role + " (scope, differential)", "mV");
    r->add({"chirp K level", opt(lvl), "mV"});
    std::optional<double> dr;
    if (dur) dr = py_round(*dur, 2);
    r->derive("chirp_k_us", opt(dr));
    r->judge("cable.chirp_k_us", dr, "lower bound: buffer");
    r->judge("usb.hs.vchirpk", lvl);
    b.all_idle();
    host.tx().set("TERM", {{"FS_RX_EN", 0}});
    return r;
}

// ---------------------------------------------------------------- Y9
const std::map<std::string, TestInfo>& tests() {
    static const std::map<std::string, TestInfo> m = {
        {"Y1", {hs_capture, "HS capture over the cable"}},  {"Y2", {hs_cdr, "HS CDR over the cable"}},
        {"Y3", {squelch_far, "squelch trip at the far end"}}, {"Y4", {term_matrix, "termination matrix"}},
        {"Y5", {attach, "FS / LS attach and line state"}},  {"Y6", {fs_packets, "FS / LS packets"}},
        {"Y7", {chirp, "device chirp"}},                    {"Y8", {soak, "long-run soak"}},
    };
    return m;
}

std::vector<TestRun> run_all(Bench& b, const std::vector<std::string>& ids, const std::vector<std::string>& directions,
                             const Json& params, const std::function<void(const std::string&, const std::string&)>& progress) {
    std::vector<TestRun> out;
    try {
        for (const auto& tid : ids) {
            for (const auto& tx : directions) {
                if (progress) progress(tid, DIRS.at(tx));
                const auto& info = tests().at(tid);
                Json args = params.is_object() && params.find(tid) ? params[tid] : Json::object();
                args["tx"] = tx;
                auto res = info.fn(b, args);
                auto p = b[tid != "Y7" ? Bench::other(tx) : tx].finish(*res);
                res->path = p;
                out.push_back({tid, tx, res});
            }
        }
    } catch (...) {
        b.all_idle();
        throw;
    }
    b.all_idle();
    return out;
}

std::pair<std::string, std::string> report(Bench& b, const std::vector<TestRun>& runs, const std::string& outdir) {
    auto order = [](const std::string& v) { return v == "marginal" ? 1 : v == "fail" ? 2 : 0; };
    Json tests_j = Json::array();
    std::string worst = "pass";
    for (const auto& tr : runs) {
        std::string v = tr.result->verdict();
        Json d = tr.result->to_dict();
        Json t = Json::object();
        t["test"] = tr.test;
        t["title"] = tests().at(tr.test).title;
        t["direction"] = DIRS.at(tr.tx);
        t["verdict"] = v;
        t["board"] = tr.result->board ? Json(*tr.result->board) : Json();
        t["derived"] = d["derived"];
        t["verdicts"] = d["verdicts"];
        t["notes"] = d["notes"];
        t["file"] = tr.result->path ? Json(*tr.result->path) : Json();
        tests_j.push_back(t);
        if (order(v) > order(worst)) worst = v;
    }
    Json boards = Json::object();
    for (const auto& role : Bench::roles()) {
        Json e = Json::object();
        e["serial"] = b[role].serial;
        e["port"] = b[role].link.transport().name();
        boards[role] = e;
    }
    Json rep = Json::object();
    rep["kind"] = "two-board report (Y9)";
    rep["created"] = now_iso();
    rep["boards"] = boards;
    rep["cable"] = b.cable;
    rep["verdict"] = worst;
    rep["tests"] = tests_j;
    Json ev = Json::array();
    for (const auto& e : b.events) {
        Json x = Json::object();
        x["t"] = py_round(e.t, 4);
        x["role"] = e.role;
        x["action"] = e.action;
        ev.push_back(x);
    }
    rep["interlock_events"] = ev;
    std::string path;
    if (!outdir.empty()) {
        fs::create_directories(outdir);
        auto t = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
        std::tm tm{};
#ifdef _WIN32
        localtime_s(&tm, &t);
#else
        localtime_r(&t, &tm);
#endif
        char ts[32];
        std::strftime(ts, sizeof ts, "%Y%m%d_%H%M%S", &tm);
        path = (fs::path(outdir) / ("Y9_" + b["A"].serial + "_" + b["B"].serial + "_" + ts + ".json")).string();
        rep.save(path, 1);
    }
    Json ld = dget(b.cable, "loss_db");
    std::string name = dget(b.cable, "name").is_string() && !b.cable["name"].as_string().empty() ? b.cable["name"].as_string() : "?";
    std::string text = "Two-board report: A = " + b["A"].serial + ", B = " + b["B"].serial + ", cable " + name +
                       (ld.is_number() ? fmt(", %.2f dB", ld.as_double()) : "") + ": " + worst;
    for (const auto& t : tests_j.as_array()) {
        std::string bad;
        for (const auto& v : t["verdicts"].as_array()) {
            std::string vd = v["verdict"].as_string();
            if (vd == "fail" || vd == "marginal") bad += (bad.empty() ? "" : ", ") + v["key"].as_string();
        }
        text += "\n" + fmt("  %-3s %-30s %-5s %-8s %s", t["test"].as_string().c_str(), t["title"].as_string().c_str(),
                           t["direction"].as_string().c_str(), t["verdict"].as_string().c_str(), bad.c_str());
    }
    return {path, text};
}

}  // namespace cable
}  // namespace afe
