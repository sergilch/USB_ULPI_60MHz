// procedure.cpp - see procedure.hpp
#include "afe/procedure.hpp"

#include <algorithm>
#include <chrono>
#include <ctime>
#include <filesystem>
#include <regex>
#include <set>

namespace afe {

namespace fs = std::filesystem;

std::string py_error_name(const std::exception& e) {
    if (dynamic_cast<const BlockMismatch*>(&e)) return "BlockMismatch";
    if (dynamic_cast<const VerifyError*>(&e)) return "VerifyError";
    if (dynamic_cast<const LinkTimeout*>(&e)) return "LinkTimeout";
    if (dynamic_cast<const LinkError*>(&e)) return "LinkError";
    if (dynamic_cast<const ReplayMismatch*>(&e)) return "ReplayMismatch";
    if (dynamic_cast<const TriggerTimeout*>(&e)) return "TimeoutError";
    if (dynamic_cast<const ProcedureError*>(&e)) return "ProcedureError";
    if (dynamic_cast<const ArgumentError*>(&e)) return "TypeError";
    if (dynamic_cast<const std::invalid_argument*>(&e)) return "ValueError";
    if (dynamic_cast<const std::out_of_range*>(&e)) return "KeyError";
    return "Exception";
}

// ====================================================================== built-in actions
static ResultPtr expect_fields(Session& s, const std::string& block, const std::string& reg, const Json& fields) {
    auto& drv = s.block(block);
    Json v = drv.decode(reg);
    std::string bad;   // Python repr of {k: (got, want)}
    for (const auto& [k, want] : fields.as_object()) {
        const Json* got = v.find(k);
        std::string g = got ? jsonable_text(*got) : "None";
        if (g != jsonable_text(want))
            bad += (bad.empty() ? "" : ", ") + py_repr(Json(k)) + ": (" + py_repr(got ? *got : Json()) + ", " +
                   py_repr(want) + ")";
    }
    auto r = s.new_result("expect", block + "." + reg + " fields", block, kw({{"fields", fields}}));
    r->derive("read", v);
    std::string lb = block, lr = reg;
    std::transform(lb.begin(), lb.end(), lb.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    std::transform(lr.begin(), lr.end(), lr.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    std::string ftext = py_repr(fields);
    r->add_verdict(lb + "." + lr, block + "." + reg + " " + ftext, v, "", bad.empty() ? PASS : FAIL, ftext, "step");
    std::string braced = "{" + bad + "}";   // a Python dict repr
    if (!bad.empty()) r->note("differs: " + braced);
    return r;
}

static ResultPtr rx_en_off(Session& s, const Json& args) {
    Args a(args, "rx_en_off");
    double dwell = a.d("dwell", 0.05);
    a.check();
    auto& rx = s.rx();
    auto r = s.new_result("X11.8", "RX_EN off", "RX");
    rx.set("CTRL", {{"RX_EN", 0}});
    auto c0 = rx.counters();
    s.clock().sleep(dwell);
    auto c1 = rx.counters();
    Json st = rx.status();
    bool ok = c0 == c1 && st["SQUELCH_A"].as_int() == 1 && st["DISC_A"].as_int() == 0;
    Json counts = Json::object();
    counts["sq"] = static_cast<long long>(RxDriver::delta16(c1.first, c0.first));
    counts["dc"] = static_cast<long long>(RxDriver::delta16(c1.second, c0.second));
    r->derive("counts", counts);
    r->derive("status", st);
    r->add_verdict("rx.en_off", "counters stopped, SQUELCH_A = 1, DISC_A = 0", static_cast<int>(ok), "", ok ? PASS : FAIL,
                   "1", "rx_board.md 10.8");
    rx.set("CTRL", {{"RX_EN", 1}});
    return r;
}

static ResultPtr tx_line_check(Session& s, const Json& args) {
    Args a(args, "tx_line_check");
    a.check();
    auto& tx = s.tx();
    auto r = s.new_result("T9.8", "TX line receivers", "TX", Json::object(), {"dp_pullup", "rxdp", "rxdm"});
    std::uint32_t term0 = tx.get("TERM");
    tx.stop();
    bool ok = true;
    for (auto [pu, wdp, wdm] : {std::tuple<int, int, int>{0, 0, 0}, std::tuple<int, int, int>{1, 1, 0}}) {
        tx.set("TERM", {{"FS_RX_EN", 1}, {"DP_PULLUP_EN", pu}, {"HS_TERM_EN", 0}});
        s.clock().sleep(0.001);
        Json st = tx.status();
        r->add({pu, st["RXDP"], st["RXDM"]});
        ok = ok && st["RXDP"].as_int() == wdp && st["RXDM"].as_int() == wdm;
    }
    tx.write("TERM", term0);
    r->add_verdict("tx.line_state", "SE0 / J follow the pull-up", static_cast<int>(ok), "", ok ? PASS : FAIL,
                   "DP/DM 0/0, 1/0", "tx_board.md 10.8");
    return r;
}

static ResultPtr reset_result(Session& s, const Json& args) {
    Args a(args, "reset_check");
    auto names = a.slist("names", {});
    a.check();
    auto r = s.new_result("R5", "reset values");
    Json d = reset_check(s, names);
    r->derive("differences", d);
    long long n = 0;
    for (const auto& kv : d.as_object()) n += static_cast<long long>(kv.second.as_array().size());
    r->add_verdict("regs.reset", "RW registers at their reset values", n, "count", n == 0 ? PASS : FAIL, "0",
                   "register map");
    return r;
}

const std::map<std::string, Action>& actions() {
    static const std::map<std::string, Action> m = {
        {"expect_fields",
         [](Session& s, const Json& args) {
             Args a(args, "expect_fields");
             std::string block = a.s("block", ""), reg = a.s("reg", "");
             Json fields = a.raw("fields", Json::object());
             a.check();
             return expect_fields(s, block, reg, fields);
         }},
        {"rx_en_off", rx_en_off},
        {"tx_line_check", tx_line_check},
        {"tx_preset", fn::tx_preset},
        {"tx_dac", fn::tx_dac},
        {"tx_amp_steps", fn::tx_amp_steps},
        {"rx_counter_rates", fn::rx_counter_rates},
        {"squelch_sweep", fn::squelch_sweep},
        {"disc_sweep", fn::disc_sweep},
        {"rx_capture_decode", fn::rx_capture_decode},
        {"rx_tap_sweep", fn::rx_tap_sweep},
        {"pll_vco_curve", fn::pll_vco_curve},
        {"pll_lock_stats", fn::pll_lock_stats},
        {"pll_reference_cases", fn::pll_reference_cases},
        {"pll_phase_stats", fn::pll_phase_stats},
        {"pll_stability", fn::pll_stability},
        {"cdr_freq_cal", fn::cdr_freq_cal},
        {"cdr_tuning_curve", fn::cdr_tuning_curve},
        {"cdr_packet_test", fn::cdr_packet_test},
        {"cdr_ber", fn::cdr_ber},
        {"cdr_bathtub", fn::cdr_bathtub},
        {"cdr_ext_data", fn::cdr_ext_data},
        {"loopback", fn::loopback},
        {"squelch_matrix", fn::squelch_matrix},
        {"tx_rx_cdr", fn::tx_rx_cdr},
        {"pll_cdr", fn::pll_cdr},
        {"reset_check", reset_result},
    };
    return m;
}

ResultPtr run_action(Session& s, const std::string& name, const Json& args) {
    auto it = actions().find(name);
    if (it == actions().end()) throw std::out_of_range("unknown action " + name);
    return it->second(s, args);
}

// ====================================================================== loading
std::string procedure_dir() { return software_dir() + "/shared/json/procedures"; }

std::vector<std::string> available_procedures() {
    std::vector<std::string> out;
    if (!fs::is_directory(procedure_dir())) return out;
    for (const auto& e : fs::directory_iterator(procedure_dir()))
        if (e.path().extension() == ".json") out.push_back(e.path().stem().string());
    std::sort(out.begin(), out.end());
    return out;
}

static const std::set<std::string> STEP_KEYS = {"id",     "title",  "kind",   "text",    "confirm", "set",
                                                "action", "args",   "expect", "measure", "optional"};
static const std::set<std::string> PROC_KEYS = {"id", "title", "src", "block", "include", "steps", "desc"};

static Json load_rec(const std::string& pid, const Limits* lim, std::set<std::string> seen) {
    if (seen.count(pid)) throw ProcedureError("include loop at " + pid);
    seen.insert(pid);
    std::string path = fs::exists(pid) ? pid : procedure_dir() + "/" + pid + ".json";
    Json p = Json::load(path);
    std::string where = fs::path(path).filename().string();
    if (!p.is_object()) throw ProcedureError(where + ": not a mapping");
    for (const auto& kv : p.as_object())
        if (!PROC_KEYS.count(kv.first) && kv.first != "generated_from")
            throw ProcedureError(where + ": unknown keys ['" + kv.first + "']");
    Json steps = Json::array();
    std::set<std::string> ids;
    if (const Json* inc = p.find("include"); inc && inc->is_array()) {
        for (const auto& i : inc->as_array()) {
            Json sub = load_rec(i.as_string(), lim, seen);
            for (const auto& st0 : sub["steps"].as_array()) {
                Json st = st0;
                std::string id = st["id"].as_string();
                if (id.find('/') == std::string::npos) st["id"] = sub["id"].as_string() + "/" + id;
                ids.insert(st["id"].as_string());
                steps.push_back(st);
            }
        }
    }
    static const std::regex ID_RE("^[a-z][a-z0-9_]*$");
    if (const Json* ss = p.find("steps"); ss && ss->is_array()) {
        for (const auto& st : ss->as_array()) {
            if (!st.is_object() || !st.find("id")) throw ProcedureError(where + ": a step without id");
            if (!st["id"].is_string() || !std::regex_match(st["id"].as_string(), ID_RE))
                throw ProcedureError(where + ": step id " + st["id"].dump() +
                                     " must be lower-case [a-z0-9_] text (YAML reads off / on / no / yes as booleans)");
            std::string id = st["id"].as_string();
            for (const auto& kv : st.as_object())
                if (!STEP_KEYS.count(kv.first))
                    throw ProcedureError(where + " step " + id + ": unknown keys ['" + kv.first + "']");
            if (ids.count(id)) throw ProcedureError(where + ": duplicate step id " + id);
            ids.insert(id);
            std::string kind = st.get_string("kind", "auto");
            if (kind != "auto" && kind != "manual") throw ProcedureError(where + " step " + id + ": kind auto | manual");
            if (const Json* a = st.find("action"); a && !actions().count(a->as_string()))
                throw ProcedureError(where + " step " + id + ": unknown action " + a->as_string());
            if (const Json* ms = st.find("measure"); ms && ms->is_array())
                for (const auto& m : ms->as_array()) {
                    for (const auto& kv : m.as_object())
                        if (kv.first != "key" && kv.first != "prompt" && kv.first != "unit" && kv.first != "label")
                            throw ProcedureError(where + " step " + id + ": measure keys key / prompt / unit / label");
                    if (lim && !lim->contains(m["key"].as_string()))
                        throw ProcedureError(where + " step " + id + ": no limit " + m["key"].as_string());
                }
            steps.push_back(st);
        }
    }
    Json out = Json::object();
    out["id"] = p["id"];
    out["title"] = p["title"];
    out["src"] = p.get_string("src", "");
    out["steps"] = steps;
    return out;
}

Json load_procedure(const std::string& pid, const Limits* lim) { return load_rec(pid, lim, {}); }

// ====================================================================== Run
Run::Run(Json p, const Session& s) : proc(std::move(p)), board(s.serial), t_start(now_iso()) {}

std::string Run::verdict() const {
    std::string worst;
    int wo = -1;
    for (const auto& kv : steps.as_object()) {
        std::string st = kv.second["status"].as_string();
        int o = verdict_order(st);
        if (o > wo) {
            wo = o;
            worst = st;
        }
    }
    return wo < 0 ? INFO : worst;
}

Json Run::to_dict() const {
    Json d = Json::object();
    d["kind"] = "afe_run";
    d["procedure"] = proc["id"];
    d["title"] = proc["title"];
    d["src"] = proc["src"];
    d["board"] = board;
    d["t_start"] = t_start;
    d["t_end"] = now_iso();
    d["verdict"] = verdict();
    d["steps"] = steps;
    Json order = Json::array();
    for (const auto& st : proc["steps"].as_array()) order.push_back(st["id"]);
    d["order"] = order;
    return d;
}

std::string Run::save(const std::string& outdir) {
    fs::create_directories(outdir);
    if (path.empty()) {
        auto t = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
        std::tm tm{};
#ifdef _WIN32
        localtime_s(&tm, &t);
#else
        localtime_r(&t, &tm);
#endif
        char ts[32];
        std::strftime(ts, sizeof ts, "%Y%m%d_%H%M%S", &tm);
        path = (fs::path(outdir) / (proc["id"].as_string() + "_" + board + "_" + ts + ".json")).string();
    }
    to_dict().save(path, 1);
    return path;
}

std::string Run::summary() const {
    std::string out = proc["title"].as_string() + " [" + board + "]: " + verdict();
    char b[64];
    for (const auto& st : proc["steps"].as_array()) {
        std::string id = st["id"].as_string();
        const Json* e = steps.find(id);
        if (!e) {
            std::snprintf(b, sizeof b, "%-8s", "-");
            out += "\n  " + std::string(b) + " " + id;
            continue;
        }
        std::snprintf(b, sizeof b, "%-8s", (*e)["status"].as_string().c_str());
        out += "\n  " + std::string(b) + " " + id + "  " + st.get_string("title", "");
        for (const auto& v : (*e)["verdicts"].as_array()) {
            std::string vd = v["verdict"].as_string();
            if (vd == FAIL || vd == MARGINAL)
                out += "\n           " + vd + " " + v["key"].as_string() + " = " + jsonable_text(v["value"]) + " " +
                       v["unit"].as_string() + " (" + v["window"].as_string() + ")";
        }
        if (!(*e)["note"].as_string().empty()) out += "\n           note: " + (*e)["note"].as_string();
    }
    return out;
}

// ====================================================================== runner
Run ProcedureRunner::run(const std::string& pid, const std::string& resume, const std::vector<std::string>& only,
                         bool stop_on_fail, const std::function<void(const Json&)>& progress) {
    Json proc = load_procedure(pid, s_.limits);
    Run run(proc, s_);
    if (!resume.empty()) {
        Json old = Json::load(resume);
        if (old.get_string("procedure", "") != proc["id"].as_string())
            throw ProcedureError(resume + " is a run of " + old.get_string("procedure", "None"));
        for (const auto& [k, v] : old["steps"].as_object()) {
            std::string st = v["status"].as_string();
            if (st == PASS || st == INFO || st == MARGINAL) run.steps[k] = v;
        }
        run.path = resume;
    }
    std::string runs = s_.outdir.empty() ? "" : (fs::path(s_.outdir) / "runs").string();
    for (const auto& st : proc["steps"].as_array()) {
        std::string id = st["id"].as_string();
        if (!only.empty() && std::find(only.begin(), only.end(), id) == only.end()) continue;
        if (run.steps.find(id)) continue;
        if (progress) progress(st);
        Json e = step(st);
        run.steps[id] = e;
        if (!runs.empty()) run.save(runs);
        if (stop_on_fail && e["status"].as_string() == FAIL) break;
    }
    if (!runs.empty()) run.save(runs);
    return run;
}

static FieldValues field_values(const Json& o) {
    FieldValues fv;
    for (const auto& [k, v] : o.as_object()) {
        if (v.is_string())
            fv.emplace_back(k, v.as_string());
        else
            fv.emplace_back(k, static_cast<std::int64_t>(v.is_bool() ? v.as_bool() : v.as_int()));
    }
    return fv;
}

Json ProcedureRunner::step(const Json& st) {
    Session& s = s_;
    Json e = Json::object();
    e["status"] = INFO;
    e["verdicts"] = Json::array();
    e["results"] = Json::array();
    e["values"] = Json::object();
    e["note"] = "";
    auto add_verdicts = [&](const std::vector<Json>& vs) {
        for (const auto& v : vs) e["verdicts"].push_back(v);
    };
    std::string id = st["id"].as_string();
    if (const Json* t = st.find("text"); t && !t->is_null() && !t->as_string().empty()) {
        std::string txt = t->as_string();
        auto a = txt.find_first_not_of(" \t\r\n"), b = txt.find_last_not_of(" \t\r\n");
        s.op->info("[" + id + "] " + (a == std::string::npos ? "" : txt.substr(a, b - a + 1)));
    }
    try {
        if (const Json* c = st.find("confirm"); c && !c->is_null() && !c->as_string().empty()) {
            if (!s.op->confirm(c->as_string())) {
                e["status"] = SKIPPED;
                e["note"] = "skipped by the operator";
                return e;
            }
        }
        if (const Json* set = st.find("set"); set && !set->is_null()) {
            auto& blk = s.block((*set)["block"].as_string());
            for (const auto& [reg, v] : (*set)["regs"].as_object()) {
                if (v.is_object())
                    blk.set(reg, field_values(v), true);
                else
                    blk.write(reg, static_cast<std::uint32_t>(v.as_int()),
                              regmap::reg(blk.rb(), reg).access == regmap::Access::RW);
            }
        }
        if (const Json* act = st.find("action"); act && !act->is_null()) {
            const Json* args = st.find("args");
            ResultPtr res = run_action(s, act->as_string(), args && !args->is_null() ? *args : Json::object());
            if (res) {
                if (save_results_ && !s.outdir.empty()) res->save(s.outdir);
                if (res->rows.size() < 400) {
                    e["results"].push_back(res->to_dict());
                } else {
                    Json d = Json::object();
                    d["func"] = res->func;
                    d["title"] = res->title;
                    d["verdict"] = res->verdict();
                    d["derived"] = res->to_dict()["derived"];
                    Json vs = Json::array();
                    for (const auto& v : res->verdicts) vs.push_back(v);
                    d["verdicts"] = vs;
                    d["notes"] = res->to_dict()["notes"];
                    e["results"].push_back(d);
                }
                add_verdicts(res->verdicts);
                if (!res->notes.empty()) {
                    std::string n;
                    for (std::size_t i = 0; i < res->notes.size(); ++i) n += (i ? "; " : "") + res->notes[i];
                    e["note"] = n;
                }
            }
        }
        if (const Json* ex = st.find("expect"); ex && !ex->is_null()) {
            auto res = expect_fields(s, (*ex)["block"].as_string(), (*ex)["reg"].as_string(), (*ex)["fields"]);
            add_verdicts(res->verdicts);
        }
        if (const Json* ms = st.find("measure"); ms && ms->is_array()) {
            for (const auto& m : ms->as_array()) {
                std::string key = m["key"].as_string();
                const Limit& lim = s.limits->at(key);
                auto v = s.measure(key, m.get_string("prompt", lim.desc), m.get_string("unit", lim.unit));
                std::string label = m.get_string("label", "");
                e["values"][label.empty() ? key : label] = v ? Json(*v) : Json();
                Json vd = Json::object();
                vd["key"] = key;
                vd["label"] = label.empty() ? lim.desc : label;
                vd["value"] = v ? Json(*v) : Json();
                vd["unit"] = lim.unit;
                vd["verdict"] = v ? lim.verdict(v) : SKIPPED;
                vd["window"] = lim.window();
                vd["src"] = lim.src;
                e["verdicts"].push_back(vd);
            }
        }
    } catch (const Cancelled&) {
        throw;
    } catch (const std::exception& ex) {   // a step error is a failed step, the run goes on
        e["status"] = FAIL;
        e["note"] = "error: " + py_error_name(ex) + ": " + ex.what();
        return e;
    }
    std::string worst;
    int wo = -1;
    bool all_skipped = true, any = false;
    for (const auto& v : e["verdicts"].as_array()) {
        std::string vd = v["verdict"].as_string();
        any = true;
        all_skipped = all_skipped && vd == SKIPPED;
        int o = verdict_order(vd);
        if (o > 0 && o > wo) {   // judged: pass / marginal / fail
            wo = o;
            worst = vd;
        }
    }
    if (wo > 0)
        e["status"] = worst;
    else if (any && all_skipped)
        e["status"] = SKIPPED;
    else
        e["status"] = INFO;
    return e;
}

}  // namespace afe
