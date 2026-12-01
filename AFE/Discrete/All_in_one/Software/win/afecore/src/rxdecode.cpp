// rxdecode.cpp - see rxdecode.hpp; loop bounds and rounding follow rxdecode.py line by line
#include "afe/rxdecode.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <numeric>
#include <sstream>
#include <stdexcept>

#include "afe/blocks.hpp"   // py_round

namespace afe::rxdecode {

namespace {
long pyround_i(double x) { return static_cast<long>(std::nearbyint(x)); }   // int(round(x))
std::string hexbyte(std::uint8_t b) {
    char s[4];
    std::snprintf(s, sizeof s, "%02X", b);
    return s;
}
int meta_int(const Meta& m, const std::string& k, int dflt) {
    std::string v = meta_get(m, k);
    return v.empty() ? dflt : std::stoi(v);
}
Json opt(const std::optional<double>& v) { return v ? Json(*v) : Json(); }
}  // namespace

std::string meta_get(const Meta& m, const std::string& key, const std::string& dflt) {
    for (const auto& [k, v] : m)
        if (k == key) return v;
    return dflt;
}

std::pair<Words, Meta> load(const std::string& path) {
    std::ifstream f(path);
    if (!f) throw std::runtime_error("cannot open " + path);
    Words words;
    Meta meta;
    std::string ln;
    while (std::getline(f, ln)) {
        auto a = ln.find_first_not_of(" \t\r\n");
        if (a == std::string::npos) continue;
        auto b = ln.find_last_not_of(" \t\r\n");
        ln = ln.substr(a, b - a + 1);
        if (ln[0] == '#') {
            std::istringstream ss(ln.substr(1));
            std::string kv;
            while (ss >> kv) {
                auto e = kv.find('=');
                if (e != std::string::npos) meta.emplace_back(kv.substr(0, e), kv.substr(e + 1));
            }
            continue;
        }
        words.push_back(static_cast<std::uint32_t>(std::stoul(ln, nullptr, 16)));
    }
    return {words, meta};
}

void save(const std::string& path, const Words& words, const Meta& meta) {
    std::ofstream f(path);
    if (!f) throw std::runtime_error("cannot write " + path);
    f << "#";
    for (const auto& [k, v] : meta) f << " " << k << "=" << v;
    f << "\n";
    char b[16];
    for (auto w : words) {
        std::snprintf(b, sizeof b, "%08X\n", w);
        f << b;
    }
}

Streams streams(const Words& words, bool slave_first) {
    Streams s;
    s.x.reserve(words.size() * 16);
    s.sq.reserve(words.size() * 8);
    s.dc.reserve(words.size() * 8);
    for (auto w : words) {
        std::uint32_t m = w & 0xFF, sl = (w >> 8) & 0xFF;
        for (int i = 0; i < 8; ++i) {
            auto a = static_cast<std::uint8_t>((sl >> i) & 1), b = static_cast<std::uint8_t>((m >> i) & 1);
            s.x.push_back(slave_first ? a : b);
            s.x.push_back(slave_first ? b : a);
            s.sq.push_back(static_cast<std::uint8_t>((w >> (16 + i)) & 1));
            s.dc.push_back(static_cast<std::uint8_t>((w >> (24 + i)) & 1));
        }
    }
    return s;
}

static std::vector<std::size_t> edges_of(const std::vector<std::uint8_t>& x) {
    std::vector<std::size_t> e;
    for (std::size_t k = 1; k < x.size(); ++k)
        if (x[k] != x[k - 1]) e.push_back(k);
    return e;
}

std::vector<Burst> recover(const std::vector<std::uint8_t>& x, int idle_bits, std::vector<double>* centres) {
    auto edges = edges_of(x);
    std::vector<Burst> bursts;
    std::size_t i = 0;
    const double n1 = static_cast<double>(x.size()) - 1;
    auto at = [&](double t) { return x[static_cast<std::size_t>(std::min<long>(pyround_i(t), static_cast<long>(x.size()) - 1))]; };
    while (i < edges.size()) {
        std::size_t j = i;
        while (j + 1 < edges.size() && static_cast<double>(edges[j + 1] - edges[j]) < idle_bits * P_NOM) ++j;
        std::vector<std::size_t> grp(edges.begin() + static_cast<std::ptrdiff_t>(i), edges.begin() + static_cast<std::ptrdiff_t>(j + 1));
        if (grp.size() >= 8) {
            std::vector<int> bits;
            double p = P_NOM;
            double t = static_cast<double>(grp[0]) - 0.5 + p / 2;
            bits.push_back(at(t));
            std::size_t ei = 1;
            double tend = static_cast<double>(grp.back()) + 8 * p;
            while (t + p < std::min(tend, n1)) {
                double tn = t + p;
                while (ei < grp.size() && static_cast<double>(grp[ei]) - 0.5 <= tn) {
                    double e = static_cast<double>(grp[ei]) - 0.5;
                    if (e > t) {
                        double err = e - (t + p / 2);
                        if (centres) centres->push_back(err / p);
                        tn += err / 4;
                        p += err / 64;
                    }
                    ++ei;
                }
                t = tn;
                bits.push_back(at(t));
            }
            bursts.push_back(Burst{grp.front(), grp.back(), std::move(bits)});
        }
        i = j + 1;
    }
    return bursts;
}

static usb::Bytes pack(const std::vector<int>& out) {
    std::size_t nb = out.size() / 8;
    usb::Bytes data(nb);
    for (std::size_t j = 0; j < nb; ++j) {
        int v = 0;
        for (int i = 0; i < 8; ++i) v |= out[8 * j + i] << i;
        data[j] = static_cast<std::uint8_t>(v);
    }
    return data;
}

static std::string extra(std::size_t n) {
    return n % 8 == 0 ? "ok" : std::to_string(n % 8) + " extra bits";
}

static std::vector<int> nrzi_d(const std::vector<int>& bits) {
    std::vector<int> d;
    for (std::size_t i = 1; i < bits.size(); ++i) d.push_back(bits[i] == bits[i - 1] ? 1 : 0);
    return d;
}

static std::size_t find_sync(const std::vector<int>& d) {
    std::size_t k = 0;
    int zeros = 0;
    while (k < d.size() && !(d[k] == 1 && zeros >= 6)) {
        zeros = d[k] == 0 ? zeros + 1 : 0;
        ++k;
    }
    return k;
}

Decoded decode_line(const std::vector<int>& bits) {
    auto d = nrzi_d(bits);
    std::size_t k = find_sync(d);
    if (k >= d.size()) return {std::nullopt, "no SYNC"};
    std::vector<int> out;
    int run = 0;
    std::size_t i = k + 1;
    bool eop = false;
    while (i < d.size()) {
        int b = d[i];
        if (run == 6) {
            if (b == 1) {
                eop = true;
                break;
            }
            run = 0;
            ++i;
            continue;
        }
        out.push_back(b);
        run = b ? run + 1 : 0;
        ++i;
    }
    if (!eop) return {std::nullopt, "no EOP"};
    if (out.size() >= 7)
        out.resize(out.size() - 7);
    else
        out.clear();
    return {pack(out), extra(out.size())};
}

Decoded decode_fsls_bits(const std::vector<int>& bits) {
    auto d = nrzi_d(bits);
    std::size_t k = find_sync(d);
    if (k >= d.size()) return {std::nullopt, "no SYNC"};
    std::vector<int> out;
    int run = 0;
    for (std::size_t i = k + 1; i < d.size(); ++i) {
        int b = d[i];
        if (run == 6) {
            if (b == 1) return {std::nullopt, "stuffing error"};
            run = 0;
            continue;
        }
        out.push_back(b);
        run = b ? run + 1 : 0;
    }
    return {pack(out), extra(out.size())};
}

static std::string status_of(const Decoded& dec) {
    if (!dec.data) return dec.status;
    return usb::check(*dec.data) + (dec.status == "ok" ? "" : ", " + dec.status);
}

static void fill(Packet& p, const Decoded& dec) {
    if (dec.data && !dec.data->empty()) {
        p.pid = usb::pid_name((*dec.data)[0]);
        p.bytes = *dec.data;
    }
    p.status = status_of(dec);
}

std::vector<Packet> analyse(const Words& words, const Meta& meta) {
    int tap_m = meta_int(meta, "tap_m", 0), tap_s = meta_int(meta, "tap_s", 7);
    Streams s = streams(words, tap_s >= tap_m);
    const auto& sq = s.sq;
    const auto& dc = s.dc;
    const long nsq = static_cast<long>(sq.size());
    std::vector<Packet> res;
    for (const auto& b : recover(s.x)) {
        Decoded dec = decode_line(b.bits);
        double t0 = static_cast<double>(b.first_edge) * SAMPLE_NS;
        double t1 = (static_cast<double>(b.last_edge) + 8 * P_NOM) * SAMPLE_NS;
        long j0 = static_cast<long>(t0 / SQ_NS);
        std::optional<long> f, r;
        for (long j = std::max(j0 - 48, 1L); j < std::min(nsq, j0 + 200); ++j)
            if (sq[static_cast<std::size_t>(j - 1)] == 1 && sq[static_cast<std::size_t>(j)] == 0) {
                f = j;
                break;
            }
        long j1 = static_cast<long>(t1 / SQ_NS);
        for (long j = std::max(j1, 1L); j < nsq; ++j)   // j1 >= 1 whenever a burst exists
            if (sq[static_cast<std::size_t>(j - 1)] == 0 && sq[static_cast<std::size_t>(j)] == 1) {
                r = j;
                break;
            }
        Packet p;
        p.t_ns = py_round(t0, 2);
        p.bits = static_cast<int>(b.bits.size());
        fill(p, dec);
        if (f) p.t_on_ns = py_round(static_cast<double>(*f) * SQ_NS - t0, 2);
        if (r) p.t_off_ns = py_round(static_cast<double>(*r) * SQ_NS - t1, 2);
        long dc_end = std::min(static_cast<long>(dc.size()), j1 + 100);
        for (long j = std::max(j0, 1L); j < dc_end; ++j)
            if (dc[static_cast<std::size_t>(j - 1)] == 0 && dc[static_cast<std::size_t>(j)] == 1)
                p.disc_ns.push_back(py_round(static_cast<double>(j) * SQ_NS - t0, 2));
        res.push_back(std::move(p));
    }
    return res;
}

double fsls_spb(const std::string& speed) {
    if (speed == "FS") return 1920.0 / 12.0;
    if (speed == "LS") return 1920.0 / 1.5;
    throw std::invalid_argument("speed " + speed + ": FS or LS");
}

std::vector<Packet> analyse_fsls(const Words& words, const Meta& meta, const std::string& speed, int idle_bits) {
    double spb = fsls_spb(speed);
    int tap_m = meta_int(meta, "tap_m", 0), tap_s = meta_int(meta, "tap_s", 7);
    Streams s = streams(words, tap_s >= tap_m);
    const auto& x = s.x;
    auto edges = edges_of(x);
    std::vector<Packet> res;
    std::size_t i = 0;
    while (i < edges.size()) {
        std::size_t j = i;
        while (j + 1 < edges.size() && static_cast<double>(edges[j + 1] - edges[j]) < idle_bits * spb) ++j;
        std::vector<std::size_t> grp(edges.begin() + static_cast<std::ptrdiff_t>(i), edges.begin() + static_cast<std::ptrdiff_t>(j + 1));
        i = j + 1;
        if (grp.size() < 4 || x[grp.front()] != 0 || x[grp.back()] != 1) continue;   // J -> K ... -> J
        std::vector<int> bits{1};
        std::vector<std::pair<int, long>> runs;
        for (std::size_t q = 0; q + 1 < grp.size(); ++q)
            runs.emplace_back(x[grp[q]], std::max(1L, pyround_i(static_cast<double>(grp[q + 1] - grp[q]) / spb)));
        long nb = 0;
        for (const auto& rn : runs) nb += rn.second;
        if (!runs.empty() && runs.back().first == 0) runs.back().second -= 2;   // the SE0 of the EOP
        for (const auto& [lvl, n] : runs) bits.insert(bits.end(), static_cast<std::size_t>(std::max(0L, n)), lvl);
        Decoded dec = decode_fsls_bits(bits);
        if (!dec.data && (static_cast<double>(grp.front()) < idle_bits * spb ||
                          static_cast<double>(x.size() - grp.back()) < idle_bits * spb))
            continue;   // cut off at the buffer start / end
        double dur_us = static_cast<double>(grp.back() - grp.front()) * SAMPLE_NS * 1e-3;
        std::optional<double> rate;
        if (nb) rate = static_cast<double>(nb) / dur_us;
        Packet p;
        p.fsls = true;
        p.t_ns = py_round(static_cast<double>(grp.front()) * SAMPLE_NS, 2);
        p.bits = static_cast<int>(bits.size()) - 1;
        fill(p, dec);
        if (rate && *rate != 0.0) p.rate_mbps = py_round(*rate, 4);
        res.push_back(std::move(p));
    }
    return res;
}

bool good(const Packet& p) {
    if (!p.bytes || p.bytes->empty()) return false;
    std::string first = p.status.substr(0, p.status.find(','));
    return first.size() >= 2 && first.compare(first.size() - 2, 2, "ok") == 0;
}

Json Packet::to_json() const {
    Json j = Json::object();
    j["t_ns"] = t_ns;
    j["bits"] = bits;
    j["pid"] = pid ? Json(*pid) : Json();
    if (bytes && !bytes->empty()) {
        Json a = Json::array();
        for (auto b : *bytes) a.push_back(hexbyte(b));
        j["bytes"] = a;
    } else {
        j["bytes"] = Json();
    }
    j["status"] = status;
    j["t_on_ns"] = opt(t_on_ns);
    j["t_off_ns"] = opt(t_off_ns);
    Json d = Json::array();
    for (double v : disc_ns) d.push_back(v);
    j["disc_ns"] = d;
    if (fsls) j["rate_mbps"] = opt(rate_mbps);
    return j;
}

Comparison compare(const std::vector<Packet>& res, const std::vector<usb::Bytes>& exp) {
    Comparison c{0, 0, static_cast<int>(exp.size()), false, {}, 0};
    std::size_t k = 0;
    for (const auto& r : res) {
        usb::Bytes got = r.bytes ? *r.bytes : usb::Bytes{};
        usb::Bytes ref = exp.empty() ? usb::Bytes{} : exp[k % exp.size()];
        std::size_t n = std::max(got.size(), ref.size());
        std::vector<int> diff;
        int bits = 0;
        for (std::size_t i = 0; i < n; ++i) {
            bool hg = i < got.size(), hr = i < ref.size();
            if (hg && hr && got[i] == ref[i]) continue;
            diff.push_back(static_cast<int>(i));
            unsigned x = (hg ? got[i] : 0u) ^ (hr ? ref[i] : 0u);
            while (x) {
                bits += static_cast<int>(x & 1u);
                x >>= 1;
            }
        }
        bool ok = diff.empty();
        if (diff.size() > 16) diff.resize(16);
        c.packets.push_back(CompareRow{r.t_ns, r.status, ok, diff, bits});
        c.bit_errors += bits;
        if (ok) ++k;
    }
    std::size_t in_order = 0;
    for (const auto& r : res)
        if (in_order < exp.size() && r.bytes && !r.bytes->empty() && *r.bytes == exp[in_order] && good(r)) ++in_order;
    for (const auto& row : c.packets)
        if (row.match) ++c.found;
    c.decoded = static_cast<int>(c.packets.size());
    c.in_order = in_order == exp.size();
    return c;
}

Json Comparison::to_json() const {
    Json j = Json::object();
    j["found"] = found;
    j["decoded"] = decoded;
    j["expected"] = expected;
    j["in_order"] = in_order;
    Json ps = Json::array();
    for (const auto& r : packets) {
        Json p = Json::object();
        p["t_ns"] = r.t_ns;
        p["status"] = r.status;
        p["match"] = r.match;
        Json bw = Json::array();
        for (int i : r.bytes_wrong) bw.push_back(i);
        p["bytes_wrong"] = bw;
        p["bit_errors"] = r.bit_errors;
        ps.push_back(p);
    }
    j["packets"] = ps;
    j["bit_errors"] = bit_errors;
    return j;
}

Interleave interleave(const Words& words, const Meta& meta) {
    int tap_m = meta_int(meta, "tap_m", 0), tap_s = meta_int(meta, "tap_s", 7);
    Streams s = streams(words, tap_s >= tap_m);
    int odd = 0, even = 0;
    for (std::size_t k = 1; k < s.x.size(); ++k)
        if (s.x[k] != s.x[k - 1]) (k & 1 ? odd : even)++;
    int n = odd + even;
    Interleave r{n, std::nullopt, std::nullopt, std::nullopt};
    if (n) {
        double frac = static_cast<double>(odd) / n;
        double skew = frac * 2 * SAMPLE_NS * 1e3;
        double fixed = skew - std::abs(tap_s - tap_m) * TAP_PS;
        double best = std::abs(tap_m + (SAMPLE_NS * 1e3 - fixed) / TAP_PS);
        r.odd_fraction = py_round(frac, 4);
        r.skew_ps = py_round(skew, 1);
        r.tap_s_estimate = py_round(best, 2);
    }
    return r;
}

Json Interleave::to_json() const {
    Json j = Json::object();
    j["edges"] = edges;
    j["odd_fraction"] = opt(odd_fraction);
    j["skew_ps"] = opt(skew_ps);
    j["tap_s_estimate"] = opt(tap_s_estimate);
    return j;
}

Eye digital_eye(const Words& words, const Meta& meta, int bins) {
    int tap_m = meta_int(meta, "tap_m", 0), tap_s = meta_int(meta, "tap_s", 7);
    Streams s = streams(words, tap_s >= tap_m);
    std::vector<double> dev;
    recover(s.x, 12, &dev);
    Eye e{static_cast<int>(dev.size()), std::vector<int>(static_cast<std::size_t>(bins), 0), std::nullopt, std::nullopt,
          std::nullopt, 1e6 / 480.0};
    for (double u : dev) {
        int b = static_cast<int>((u + 0.5) * bins);   // truncation toward zero, as int()
        e.hist[static_cast<std::size_t>(std::clamp(b, 0, bins - 1))]++;
    }
    if (dev.empty()) return e;
    double mean = std::accumulate(dev.begin(), dev.end(), 0.0) / static_cast<double>(dev.size());
    double ss = 0;
    for (double d : dev) ss += (d - mean) * (d - mean);
    double rms = std::sqrt(ss / static_cast<double>(dev.size()));
    auto [mn, mx] = std::minmax_element(dev.begin(), dev.end());
    e.pp_ps = py_round((*mx - *mn) * e.ui_ps, 1);
    e.rms_ps = py_round(rms * e.ui_ps, 1);
    e.mean_ui = py_round(mean, 4);
    return e;
}

Json Eye::to_json() const {
    Json j = Json::object();
    j["edges"] = edges;
    Json h = Json::array();
    for (int v : hist) h.push_back(v);
    j["hist"] = h;
    j["pp_ps"] = opt(pp_ps);
    j["rms_ps"] = opt(rms_ps);
    j["mean_ui"] = opt(mean_ui);
    j["ui_ps"] = ui_ps;
    return j;
}

}  // namespace afe::rxdecode
