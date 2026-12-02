// golden_runner.cpp - see golden_runner.hpp
#include "golden_runner.hpp"

#include "afe/procedure.hpp"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <sstream>

#include "afe/rxdecode.hpp"

using afe::Json;

namespace golden {

std::string golden_dir() { return std::string(AFE_SOFTWARE_DIR) + "/shared/golden"; }

std::vector<std::string> golden_files() {
    std::vector<std::string> out;
    for (const auto& e : std::filesystem::directory_iterator(golden_dir()))
        if (e.path().extension() == ".json") out.push_back(e.path().string());
    std::sort(out.begin(), out.end());
    return out;
}

std::uint32_t crc32_words(const std::vector<std::uint32_t>& words) {
    static std::uint32_t table[256];
    static bool init = false;
    if (!init) {
        for (std::uint32_t i = 0; i < 256; ++i) {
            std::uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            table[i] = c;
        }
        init = true;
    }
    std::uint32_t c = 0xFFFFFFFFu;
    for (auto w : words)
        for (int k = 0; k < 4; ++k) c = table[(c ^ (w >> (8 * k))) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

namespace {
Json regvalues(const afe::RegValues& v) {
    Json o = Json::object();
    for (const auto& [k, x] : v) o[k] = static_cast<long long>(x);
    return o;
}
Json opt(const std::optional<double>& v) { return v ? Json(*v) : Json(); }

afe::FieldValues fields_of(const Json& obj) {
    afe::FieldValues fv;
    for (const auto& [k, v] : obj.as_object()) {
        if (v.is_string())
            fv.emplace_back(k, v.as_string());
        else
            fv.emplace_back(k, static_cast<std::int64_t>(v.as_int()));
    }
    return fv;
}

std::vector<std::string> names_of(const Json& arr) {
    std::vector<std::string> n;
    for (const auto& x : arr.as_array()) n.push_back(x.as_string());
    return n;
}

Json capture_result(const std::vector<std::uint32_t>& words, const afe::CaptureMeta& m, const std::string& speed) {
    afe::rxdecode::Meta meta{{"trig", m.trig},
                             {"pre", std::to_string(m.pre)},
                             {"aw", std::to_string(m.aw)},
                             {"trig_addr", std::to_string(m.trig_addr)},
                             {"tap_m", std::to_string(m.tap_m)},
                             {"tap_s", std::to_string(m.tap_s)}};
    Json out = Json::object();
    out["meta"] = m.to_json();
    out["n"] = static_cast<long long>(words.size());
    out["crc32"] = static_cast<long long>(crc32_words(words));
    Json pk = Json::array();
    if (speed == "HS") {
        for (const auto& p : afe::rxdecode::analyse(words, meta)) pk.push_back(p.to_json());
        out["packets"] = pk;
        out["interleave"] = afe::rxdecode::interleave(words, meta).to_json();
        out["eye"] = afe::rxdecode::digital_eye(words, meta).to_json();
    } else {
        for (const auto& p : afe::rxdecode::analyse_fsls(words, meta, speed)) pk.push_back(p.to_json());
        out["packets"] = pk;
    }
    return out;
}

bool has(const Json& o, std::size_t i) { return o.size() > i; }
}  // namespace

Json strip_times(const Json& x) {
    if (x.is_object()) {
        Json o = Json::object();
        for (const auto& [k, v] : x.as_object())
            if (k != "t_start" && k != "t_end") o[k] = strip_times(v);
        return o;
    }
    if (x.is_array()) {
        Json a = Json::array();
        for (const auto& v : x.as_array()) a.push_back(strip_times(v));
        return a;
    }
    return x;
}

afe::BlockDriver& Runner::driver(const std::string& name) {
    if (session_) return session_->driver(name);
    auto it = drv_.find(name);
    if (it == drv_.end()) it = drv_.emplace(name, afe::make_driver(name, link_)).first;
    return *it->second;
}

Json Runner::run(const Json& ops) {
    Json out = Json::array();
    for (const auto& o : ops.as_array()) out.push_back(op(o));
    return out;
}

Json Runner::op(const Json& o) {
    auto err = [](const char* n) {
        Json e = Json::object();
        e["error"] = n;
        return e;
    };
    try {
        return op_inner(o);
    } catch (const afe::BlockMismatch&) {
        return err("BlockMismatch");
    } catch (const afe::VerifyError&) {
        return err("VerifyError");
    } catch (const afe::LinkTimeout&) {
        return err("LinkTimeout");
    } catch (const afe::LinkError&) {
        return err("LinkError");
    } catch (const afe::ReplayMismatch&) {
        return err("ReplayMismatch");
    } catch (const afe::TriggerTimeout&) {
        return err("TimeoutError");
    } catch (const afe::ArgumentError&) {
        return err("TypeError");
    } catch (const std::invalid_argument&) {
        return err("ValueError");
    } catch (const std::out_of_range&) {
        return err("KeyError");
    }
}

Json Runner::op_inner(const Json& o) {
    const std::string& k = o[0].as_string();
    auto& L = link_;
    if (k == "identify") return std::string(L.identify().name);
    if (k == "read_id") return static_cast<long long>(L.read_id());
    if (k == "resync") return static_cast<long long>(L.resync());
    if (k == "select") return L.select(afe::regmap::block(o[1].as_string()));
    if (k == "select_release") {
        L.select_release();
        return Json();
    }
    if (k == "raw") {   // bytes as they are, e.g. a cut frame
        std::istringstream ss(o[1].as_string());
        afe::Bytes out;
        for (unsigned v; ss >> std::hex >> v;) out.push_back(static_cast<std::uint8_t>(v));
        L.transport().write(out);
        return Json();
    }
    if (k == "stats") {
        const auto& s = L.stats();
        Json j = Json::object();
        j["batches"] = s.batches;
        j["reads"] = s.reads;
        j["writes"] = s.writes;
        j["bytes_out"] = s.bytes_out;
        j["bytes_in"] = s.bytes_in;
        j["timeouts"] = s.timeouts;
        j["resyncs"] = s.resyncs;
        j["retries"] = s.retries;
        j["dumps"] = s.dumps;
        j["dump_rereads"] = s.dump_rereads;
        return j;
    }
    if (k == "sleep") {
        L.clock().sleep(o[1].as_double());
        return Json();
    }
    if (k == "read_regs") return regvalues(L.read_regs(afe::regmap::block(o[1].as_string()), names_of(o[2])));
    if (k == "write_reg") {
        L.write_reg(afe::regmap::block(o[1].as_string()), o[2].as_string(), static_cast<std::uint32_t>(o[3].as_int()),
                    o[4].as_bool());
        return Json();
    }
    if (k == "write_fields")
        return static_cast<long long>(
            L.write_fields(afe::regmap::block(o[1].as_string()), o[2].as_string(), fields_of(o[3]), o[4].as_bool()));
    if (k == "pulse") {
        L.pulse(afe::regmap::block(o[1].as_string()), o[2].as_string(), o[3].as_string());
        return Json();
    }
    if (k == "dump") {
        auto w = L.dump(static_cast<std::uint32_t>(o[1].as_int()), static_cast<std::uint32_t>(o[2].as_int()),
                        o[3].as_bool(), static_cast<int>(o[4].as_int()));
        Json j = Json::object();
        j["n"] = static_cast<long long>(w.size());
        j["crc32"] = static_cast<long long>(crc32_words(w));
        return j;
    }
    if (k == "link_check") {
        auto c = L.link_check(static_cast<int>(o[1].as_int()));
        Json j = Json::object();
        j["block"] = c.block;
        j["rtt_one_ms"] = c.rtt_one_ms;
        j["rtt_batch64_ms"] = c.rtt_batch64_ms;
        j["reads"] = c.reads;
        j["errors"] = c.errors;
        j["reads_per_s"] = c.reads_per_s;
        return j;
    }
    if (k == "switch") {
        if (board_) board_->set_switches(static_cast<int>(o[1].as_int()));
        return Json();
    }
    if (k == "fault") {
        if (board_) {
            const std::string& n = o[1].as_string();
            auto& f = board_->faults;
            if (n == "drop_replies") f.drop_replies = static_cast<int>(o[2].as_int());
            else if (n == "mute_until") f.mute_until = o[2].as_double();
            else if (n == "dump_drop_at") f.dump_drop_at = static_cast<long>(o[2].as_int());
            else if (n == "random_writes") f.random_writes = static_cast<int>(o[2].as_int());
            else if (n == "old_fw") f.old_fw = o[2].as_bool();
            else if (n == "garbage") {
                f.garbage.clear();
                for (const auto& b : o[2].as_array()) f.garbage.push_back(static_cast<std::uint8_t>(b.as_int()));
            } else
                throw std::invalid_argument("fault " + n);
        }
        return Json();
    }
    if (k == "drv") return drv(o[1].as_string(), o[2].as_string(), o, 3);
    if (k == "run") {
        auto r = afe::run_action(*session_, o[1].as_string(), has(o, 2) ? o[2] : Json::object());
        return strip_times(r->to_dict());
    }
    if (k == "proc") {
        Json opts = has(o, 2) ? o[2] : Json::object();
        std::vector<std::string> only;
        if (const Json* v = opts.find("only"); v && v->is_array())
            for (const auto& x : v->as_array()) only.push_back(x.as_string());
        const Json* sf = opts.find("stop_on_fail");
        afe::ProcedureRunner pr(*session_);
        auto run = pr.run(o[1].as_string(), "", only, sf && sf->as_bool());
        return strip_times(run.to_dict());
    }
    if (k == "cal") return session_->cal.as_dict();
    throw std::invalid_argument("unknown op " + k);
}

Json Runner::drv(const std::string& blk, const std::string& m, const Json& o, std::size_t a) {
    afe::BlockDriver& d = driver(blk);
    auto i32 = [&](std::size_t i) { return static_cast<int>(o[i].as_int()); };
    auto u32 = [&](std::size_t i) { return static_cast<std::uint32_t>(o[i].as_int()); };
    // ---- generic
    if (m == "read") return regvalues(has(o, a) ? d.read(names_of(o[a])) : d.read());
    if (m == "get") return static_cast<long long>(d.get(o[a].as_string()));
    if (m == "field")
        return static_cast<long long>(d.field(o[a].as_string(), o[a + 1].as_string(), has(o, a + 2) ? o[a + 2].as_bool() : true));
    if (m == "write") {
        d.write(o[a].as_string(), u32(a + 1), has(o, a + 2) && o[a + 2].as_bool());
        return Json();
    }
    if (m == "set") {
        std::vector<afe::RegSetting> regs;
        for (const auto& [r, v] : o[a].as_object()) {
            if (v.is_object())
                regs.emplace_back(r, fields_of(v));
            else
                regs.emplace_back(r, static_cast<std::uint32_t>(v.as_int()));
        }
        d.set(regs, has(o, a + 1) && o[a + 1].as_bool());
        return Json();
    }
    if (m == "pulse") {
        d.pulse(o[a].as_string(), o[a + 1].as_string());
        return Json();
    }
    if (m == "decode") return d.decode(o[a].as_string(), has(o, a + 1) ? std::optional<std::uint32_t>(u32(a + 1)) : std::nullopt);
    if (m == "status") return d.status();
    if (m == "summary") return d.summary();
    if (m == "shadow") {
        Json j = Json::object();
        for (const auto& [k, v] : d.shadow()) j[k] = static_cast<long long>(v.value);
        return j;
    }
    // ---- TX
    if (blk == "TX") {
        auto& tx = static_cast<afe::TxDriver&>(d);
        if (m == "preset") return tx.preset(o[a].as_string()), Json();
        if (m == "line_state") return tx.line_state();
        if (m == "set_amp") return tx.set_amp(i32(a)), Json();
        if (m == "dac_override") return tx.dac_override(o[a].is_null() ? std::nullopt : std::optional<int>(i32(a))), Json();
        if (m == "load_buffer") return tx.load_buffer(afe::from_hex(o[a].as_string())), Json();
        if (m == "stop") return tx.stop(), Json();
        if (m == "idle") return tx.idle(), Json();
        if (m == "start") {
            auto opt_u = [&](std::size_t i) {
                return has(o, i) && !o[i].is_null() ? std::optional<std::uint32_t>(u32(i)) : std::nullopt;
            };
            tx.start(has(o, a) ? o[a].as_string() : "TEST_PACKET", has(o, a + 1) ? o[a + 1].as_string() : "HS",
                     has(o, a + 2) ? o[a + 2].as_bool() : true, opt_u(a + 3), opt_u(a + 4));
            return Json();
        }
    }
    // ---- RX
    if (blk == "RX") {
        auto& rx = static_cast<afe::RxDriver&>(d);
        if (m == "trips_mv") {
            auto [a1, b1] = rx.trips_mv();
            return Json(Json::Array{a1, b1});
        }
        if (m == "set_thresholds") {
            rx.set_thresholds(o[a].is_null() ? std::nullopt : std::optional<int>(i32(a)),
                              has(o, a + 1) && !o[a + 1].is_null() ? std::optional<int>(i32(a + 1)) : std::nullopt);
            return Json();
        }
        if (m == "counters") {
            auto [a1, b1] = rx.counters();
            return Json(Json::Array{static_cast<long long>(a1), static_cast<long long>(b1)});
        }
        if (m == "capture") {
            Json kw = has(o, a + 2) ? o[a + 2] : Json::object();
            std::string speed = has(o, a + 3) ? o[a + 3].as_string() : "HS";
            auto [w, meta] = rx.capture(o[a].as_string(), i32(a + 1), kw.get_double("timeout", 10.0),
                                        kw.contains("verify") ? kw["verify"].as_bool() : true);
            return capture_result(w, meta, speed);
        }
        if (m == "arm") return rx.arm(o[a].as_string(), i32(a + 1)), Json();
        if (m == "wait_done") return rx.wait_done(o[a].as_double());
    }
    // ---- PLL
    if (blk == "PLL") {
        auto& pll = static_cast<afe::PllDriver&>(d);
        if (m == "enable") return pll.enable(has(o, a) ? o[a].as_bool() : true), Json();
        if (m == "f_bit") return pll.f_bit(has(o, a) ? o[a].as_double() : 26e6, has(o, a + 1) && o[a + 1].as_bool());
        if (m == "f_ref") return pll.f_ref(has(o, a) ? o[a].as_double() : 26e6);
        if (m == "vtune_v") return pll.vtune_v();
        if (m == "lock_cycle") {
            auto [a1, b1] = pll.lock_cycle();
            return Json(Json::Array{static_cast<long long>(a1), static_cast<long long>(b1)});
        }
        if (m == "set_refsel") return pll.set_refsel(o[a].as_string(), has(o, a + 1) && o[a + 1].as_bool()), Json();
        if (m == "set_open_loop")
            return pll.set_open_loop(o[a].as_bool(), has(o, a + 1) ? std::optional<int>(i32(a + 1)) : std::nullopt), Json();
        if (m == "lol_clear") return pll.lol_clear(), Json();
    }
    // ---- CDR
    if (blk == "CDR") {
        auto& cdr = static_cast<afe::CdrDriver&>(d);
        if (m == "enable") return cdr.enable(has(o, a) ? o[a].as_bool() : true), Json();
        if (m == "freq_hz") return cdr.freq_hz(has(o, a) ? o[a].as_bool() : true);
        if (m == "ppm") return cdr.ppm(has(o, a) ? o[a].as_bool() : true);
        if (m == "set_coarse_source") return cdr.set_coarse_source(o[a].as_string()), Json();
        if (m == "set_data_source") return cdr.set_data_source(o[a].as_string()), Json();
        if (m == "set_coarse") return cdr.set_coarse(i32(a)), Json();
        if (m == "set_va") return cdr.set_va(i32(a)), Json();
        if (m == "set_idly") return cdr.set_idly(i32(a)), Json();
        if (m == "set_txmode")
            return cdr.set_txmode(o[a].as_string(), has(o, a + 1) ? std::optional<int>(i32(a + 1)) : std::nullopt,
                                  has(o, a + 2) ? std::optional<int>(i32(a + 2)) : std::nullopt),
                   Json();
        if (m == "clear") return cdr.clear(), Json();
        if (m == "counters") {
            Json j = Json::object();
            for (const auto& [k, v] : cdr.counters(has(o, a) ? o[a].as_bool() : true)) j[k] = static_cast<long long>(v);
            return j;
        }
        if (m == "ber") {
            auto b = afe::CdrDriver::ber(o[a].as_double(), o[a + 1].as_double());
            return Json(Json::Array{b.bits, b.errors, opt(b.ber), opt(b.upper95)});
        }
    }
    throw std::invalid_argument("driver op " + blk + "." + m);
}

std::string diff(const Json& got, const Json& want, const std::string& path, double rel) {
    auto num = [](const Json& j) { return j.is_number() || j.is_bool(); };
    if (num(got) && num(want)) {
        double a = got.as_double(), b = want.as_double();
        if (a == b || (std::isnan(a) && std::isnan(b))) return "";
        if (std::abs(a - b) <= rel * std::max(std::abs(a), std::abs(b)) + 1e-12) return "";
        return path + ": " + got.dump() + " != " + want.dump();
    }
    if (got.type() != want.type()) return path + ": " + got.dump() + " != " + want.dump();
    if (got.is_array()) {
        if (got.size() != want.size())
            return path + ": length " + std::to_string(got.size()) + " != " + std::to_string(want.size());
        for (std::size_t i = 0; i < got.size(); ++i) {
            std::string d = diff(got[i], want[i], path + "[" + std::to_string(i) + "]", rel);
            if (!d.empty()) return d;
        }
        return "";
    }
    if (got.is_object()) {
        for (const auto& [k, v] : want.as_object()) {
            const Json* g = got.find(k);
            if (!g) return path + "." + k + ": missing";
            std::string d = diff(*g, v, path + "." + k, rel);
            if (!d.empty()) return d;
        }
        for (const auto& kv : got.as_object())
            if (!want.contains(kv.first)) return path + "." + kv.first + ": unexpected";
        return "";
    }
    return got == want ? "" : path + ": " + got.dump() + " != " + want.dump();
}

}  // namespace golden
