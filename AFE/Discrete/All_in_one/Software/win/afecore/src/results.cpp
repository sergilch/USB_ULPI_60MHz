// results.cpp - see results.hpp
#include "afe/results.hpp"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <regex>

namespace afe {

namespace fs = std::filesystem;

int verdict_order(const std::string& v) {
    if (v == FAIL) return 3;
    if (v == MARGINAL) return 2;
    if (v == PASS) return 1;
    if (v == INFO) return 0;
    return -1;
}

std::string software_dir() {
    // the environment first: an installed afebench.exe sets it to its own folder
#ifdef _WIN32
    char* env = nullptr;
    std::size_t n = 0;
    if (_dupenv_s(&env, &n, "AFE_SOFTWARE_DIR") == 0 && env) {
        std::string r = env;
        std::free(env);
        if (!r.empty()) return r;
    }
#else
    if (const char* env = std::getenv("AFE_SOFTWARE_DIR"); env && *env) return env;
#endif
#ifdef AFE_SOFTWARE_DIR
    return AFE_SOFTWARE_DIR;
#else
    return ".";
#endif
}

std::string now_iso() {
    auto t = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &t);
#else
    localtime_r(&t, &tm);
#endif
    char b[40], z[8];
    std::strftime(b, sizeof b, "%Y-%m-%dT%H:%M:%S", &tm);
    std::strftime(z, sizeof z, "%z", &tm);   // +0100 -> +01:00
    std::string zs(z);
    if (zs.size() == 5) zs = zs.substr(0, 3) + ":" + zs.substr(3);
    return std::string(b) + zs;
}

std::string fmt_g(double v, int prec) {
    char b[48];
    std::snprintf(b, sizeof b, "%.*g", prec, v);
    return b;
}

// ====================================================================== limits
static const char* KEYS[] = {"desc", "unit", "kind", "min", "max", "exp_min", "exp_max", "typ", "src"};

std::string Limit::verdict(std::optional<double> value) const {
    if (kind == "info") return INFO;
    if (!value || std::isnan(*value)) return FAIL;
    double v = *value;
    if ((min && v < *min) || (max && v > *max)) return FAIL;
    if ((exp_min && v < *exp_min) || (exp_max && v > *exp_max)) return MARGINAL;
    return PASS;
}

std::string Limit::window() const {
    if (kind == "info") return typ ? "typ " + fmt_g(*typ) + " " + unit : "-";
    if (min && max) return fmt_g(*min) + " .. " + fmt_g(*max) + " " + unit;
    if (min) return ">= " + fmt_g(*min) + " " + unit;
    return "<= " + fmt_g(*max) + " " + unit;
}

Limits Limits::from_json(const Json& d) {
    if (d.get_int("version", 0) != 1) throw LimitError("unsupported limits version");
    static const std::regex ID_RE("^[a-z][a-z0-9_]*(\\.[a-z0-9_]+)+$");
    Limits out;
    const Json* lims = d.find("limits");
    if (!lims || lims->is_null()) return out;
    for (const auto& [id, e] : lims->as_object()) {
        std::string where = "limit " + id;
        if (!std::regex_match(id, ID_RE)) throw LimitError(where + ": id must be dotted lower case");
        for (const auto& kv : e.as_object()) {
            bool known = false;
            for (const char* k : KEYS) known |= kv.first == k;
            if (!known) throw LimitError(where + ": unknown key " + kv.first);
        }
        Limit l;
        l.id = id;
        for (const char* k : {"desc", "unit", "kind", "src"}) {
            const Json* v = e.find(k);
            if (!v || v->is_null() || (v->is_string() && v->as_string().empty()))
                throw LimitError(where + ": '" + k + "' missing");
        }
        auto text = [&](const char* k) { const Json& v = e[k]; return v.is_string() ? v.as_string() : v.dump(); };
        l.desc = text("desc");
        l.unit = text("unit");
        l.kind = text("kind");
        l.src = text("src");
        if (l.kind != "limit" && l.kind != "info") throw LimitError(where + ": kind must be limit or info");
        auto num = [&](const char* k) -> std::optional<double> {
            const Json* v = e.find(k);
            if (!v || v->is_null()) return std::nullopt;
            if (!v->is_number()) throw LimitError(where + ": " + k + " must be a number");
            return v->as_double();
        };
        l.min = num("min");
        l.max = num("max");
        l.exp_min = num("exp_min");
        l.exp_max = num("exp_max");
        l.typ = num("typ");
        if (l.kind == "limit" && !l.min && !l.max) throw LimitError(where + ": a limit needs min and / or max");
        if (l.kind == "info" && (l.min || l.max || l.exp_min || l.exp_max))
            throw LimitError(where + ": info entries carry typ only");
        double lo = l.min ? *l.min : -HUGE_VAL, hi = l.max ? *l.max : HUGE_VAL;
        if (lo > hi) throw LimitError(where + ": min > max");
        double elo = l.exp_min ? *l.exp_min : lo, ehi = l.exp_max ? *l.exp_max : hi;
        if (!(lo <= elo && elo <= ehi && ehi <= hi)) throw LimitError(where + ": expected window must lie inside min..max");
        out.m_[id] = std::move(l);
    }
    return out;
}

Limits Limits::load(const std::string& path) {
    return from_json(Json::load(path.empty() ? software_dir() + "/shared/json/aio_limits.json" : path));
}

const Limit* Limits::find(const std::string& id) const {
    auto it = m_.find(id);
    return it == m_.end() ? nullptr : &it->second;
}

const Limit& Limits::at(const std::string& id) const {
    if (const Limit* l = find(id)) return *l;
    throw std::out_of_range("no limit '" + id + "' in aio_limits.yaml");
}

// ====================================================================== Result
Result::Result(std::string f, std::string t, std::optional<std::string> blk, std::optional<std::string> brd, Json s,
               std::vector<std::string> cols, const Limits* lim)
    : func(std::move(f)), title(std::move(t)), block(std::move(blk)), board(std::move(brd)),
      settings(s.is_null() ? Json::object() : std::move(s)), columns(std::move(cols)), t_start(now_iso()),
      limits(lim) {}

void Result::add(Json::Array values) {
    if (!columns.empty() && values.size() != columns.size())
        throw std::invalid_argument(func + ": " + std::to_string(values.size()) + " values for " +
                                    std::to_string(columns.size()) + " columns");
    rows.push_back(std::move(values));
}

std::vector<Json> Result::column(const std::string& name) const {
    std::size_t i = 0;
    while (i < columns.size() && columns[i] != name) ++i;
    if (i == columns.size()) throw std::out_of_range(func + ": no column " + name);
    std::vector<Json> out;
    for (const auto& r : rows) out.push_back(r[i]);
    return out;
}

std::vector<double> Result::column_d(const std::string& name) const {
    std::vector<double> out;
    for (const auto& v : column(name))
        if (v.is_number() || v.is_bool()) out.push_back(v.as_double());
    return out;
}

Json Result::derive(const std::string& key, Json value) {
    derived[key] = value;
    return value;
}

void Result::add_verdict(const std::string& key, const std::string& label, Json value, const std::string& unit,
                         const std::string& verdict, const std::string& window, const std::string& src) {
    Json v = Json::object();
    v["key"] = key;
    v["label"] = label;
    v["value"] = std::move(value);
    v["unit"] = unit;
    v["verdict"] = verdict;
    v["window"] = window;
    v["src"] = src;
    verdicts.push_back(std::move(v));
}

std::string Result::judge(const std::string& key, std::optional<double> value, const std::string& label) {
    static const Limits dflt = Limits::load();
    const Limits& L = limits ? *limits : dflt;
    const Limit* lim = L.find(key);
    if (!lim) throw std::out_of_range("no limit '" + key + "' in aio_limits.yaml");
    std::string v = value ? lim->verdict(value) : SKIPPED;
    add_verdict(key, label.empty() ? lim->desc : label, value ? Json(*value) : Json(), lim->unit, v, lim->window(), lim->src);
    return v;
}

std::string Result::verdict() const {
    std::string worst;
    int wo = -1;
    for (const auto& v : verdicts) {
        std::string s = v["verdict"].as_string();
        int o = verdict_order(s);
        if (o > wo) {
            wo = o;
            worst = s;
        }
    }
    return wo < 0 ? INFO : worst;
}

static Json jsonable(const Json& x) {
    if (x.type() == Json::Type::Double && !std::isfinite(x.as_double())) return Json();
    if (x.is_array()) {
        Json a = Json::array();
        for (const auto& v : x.as_array()) a.push_back(jsonable(v));
        return a;
    }
    if (x.is_object()) {
        Json o = Json::object();
        for (const auto& [k, v] : x.as_object()) o[k] = jsonable(v);
        return o;
    }
    return x;
}

Json Result::to_dict() const {
    Json d = Json::object();
    d["func"] = func;
    d["title"] = title;
    d["block"] = block ? Json(*block) : Json();
    d["board"] = board ? Json(*board) : Json();
    d["t_start"] = t_start;
    d["t_end"] = t_end.empty() ? now_iso() : t_end;
    d["settings"] = settings;
    Json cols = Json::array();
    for (const auto& c : columns) cols.push_back(c);
    d["columns"] = cols;
    Json rs = Json::array();
    for (const auto& r : rows) rs.push_back(Json(r));
    d["rows"] = rs;
    d["derived"] = derived;
    Json vs = Json::array();
    for (const auto& v : verdicts) vs.push_back(v);
    d["verdicts"] = vs;
    d["verdict"] = verdict();
    Json ns = Json::array();
    for (const auto& n : notes) ns.push_back(n);
    d["notes"] = ns;
    Json fs_ = Json::array();
    for (const auto& f : files) fs_.push_back(f);
    d["files"] = fs_;
    return jsonable(d);
}

static std::string csv_cell(const Json& v) {
    std::string s;
    if (v.is_null()) return "";
    if (v.is_bool()) return v.as_bool() ? "True" : "False";
    if (v.is_string()) s = v.as_string();
    else if (v.type() == Json::Type::Double) s = jsonable_text(v);
    else s = v.dump();
    if (s.find_first_of(",\"\n\r") != std::string::npos) {
        std::string q = "\"";
        for (char c : s) q += c == '"' ? std::string("\"\"") : std::string(1, c);
        return q + "\"";
    }
    return s;
}

std::string Result::save(const std::string& outdir, const std::string& stem_in) {
    if (t_end.empty()) t_end = now_iso();
    fs::create_directories(outdir);
    std::string stem = stem_in;
    if (stem.empty()) {
        auto now = std::chrono::system_clock::now();
        auto t = std::chrono::system_clock::to_time_t(now);
        auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count() % 1000;
        std::tm tm{};
#ifdef _WIN32
        localtime_s(&tm, &t);
#else
        localtime_r(&t, &tm);
#endif
        char ts[40];
        std::strftime(ts, sizeof ts, "%Y%m%d_%H%M%S", &tm);
        char msb[8];
        std::snprintf(msb, sizeof msb, "_%03d", static_cast<int>(ms));
        std::string b = std::regex_replace(board.value_or(""), std::regex("[^A-Za-z0-9_.-]+"), "_");
        while (!b.empty() && b.front() == '_') b.erase(b.begin());
        while (!b.empty() && b.back() == '_') b.pop_back();
        stem = func + (b.empty() ? "" : "_" + b) + "_" + ts + msb;
    }
    std::string base = (fs::path(outdir) / stem).string();
    if (!columns.empty() && !rows.empty()) {
        std::ofstream f(base + ".csv", std::ios::binary);
        for (std::size_t i = 0; i < columns.size(); ++i) f << (i ? "," : "") << csv_cell(Json(columns[i]));
        f << "\r\n";
        for (const auto& r : rows) {
            for (std::size_t i = 0; i < r.size(); ++i) f << (i ? "," : "") << csv_cell(r[i]);
            f << "\r\n";
        }
        files.push_back(fs::path(base + ".csv").filename().string());
    }
    to_dict().save(base + ".json", 1);
    path = base + ".json";
    return *path;
}

std::string jsonable_text(const Json& v) {
    switch (v.type()) {
    case Json::Type::Null: return "None";
    case Json::Type::Bool: return v.as_bool() ? "True" : "False";
    case Json::Type::Double: {
        // Python repr of a float: shortest round trip
        std::string s = Json(v.as_double()).dump();
        return s;
    }
    case Json::Type::String: return v.as_string();
    default: return v.dump();
    }
}

std::string py_repr(const Json& v) {
    switch (v.type()) {
    case Json::Type::String: {
        const std::string& s = v.as_string();
        char q = s.find('\'') != std::string::npos && s.find('"') == std::string::npos ? '"' : '\'';
        std::string out(1, q);
        for (char c : s) {
            if (c == '\\' || c == q) out += '\\';
            out += c;
        }
        return out + q;
    }
    case Json::Type::Array: {
        std::string out = "[";
        bool first = true;
        for (const auto& x : v.as_array()) {
            out += (first ? "" : ", ") + py_repr(x);
            first = false;
        }
        return out + "]";
    }
    case Json::Type::Object: {
        std::string out = "{";
        bool first = true;
        for (const auto& [k, x] : v.as_object()) {
            out += (first ? "" : ", ") + py_repr(Json(k)) + ": " + py_repr(x);
            first = false;
        }
        return out + "}";
    }
    default: return jsonable_text(v);
    }
}

std::string Result::summary() const {
    std::string s = func + " " + title + (board ? " [" + *board + "]" : "") + ": " + verdict();
    for (const auto& [k, v] : derived.as_object()) {
        if ((v.is_array() || v.is_object()) && v.dump().size() > 100) continue;
        s += "\n  " + k + " = " + (v.type() == Json::Type::Double ? fmt_g(v.as_double()) : jsonable_text(v));
    }
    for (const auto& v : verdicts) {
        const Json& val = v["value"];
        std::string vs = val.type() == Json::Type::Double ? fmt_g(val.as_double()) : jsonable_text(val);
        char b[32];
        std::snprintf(b, sizeof b, "%-8s", v["verdict"].as_string().c_str());
        s += "\n  " + std::string(b) + " " + v["key"].as_string() + " = " + vs + " " + v["unit"].as_string() + "  (" +
             v["window"].as_string() + ")";
    }
    for (const auto& n : notes) s += "\n  note: " + n;
    return s;
}

// ====================================================================== calibration DB
Calibration::Calibration(std::string p, std::string b) : path(std::move(p)), board(std::move(b)) {
    if (!path.empty() && fs::exists(path)) {
        Json d = Json::load(path);
        if (const Json* v = d.find("values")) data_ = *v;
        if (const Json* h = d.find("history")) history_ = *h;
        board = d.get_string("board", board);
    }
}

Calibration Calibration::for_board(const std::string& caldir, const std::string& serial) {
    return Calibration((fs::path(caldir) / (serial + ".json")).string(), serial);
}

Json Calibration::get(const std::string& key) const {
    const Json* e = data_.find(key);
    return e ? (*e)["value"] : Json();
}

std::optional<double> Calibration::get_double(const std::string& key) const {
    Json v = get(key);
    if (v.is_number()) return v.as_double();
    return std::nullopt;
}

void Calibration::set(const std::string& key, Json value, const std::string& src, const std::string& t) {
    Json e = Json::object();
    e["value"] = value;
    e["t"] = t.empty() ? now_iso() : t;
    e["src"] = src;
    data_[key] = e;
    Json h = Json::object();
    h["key"] = key;
    h["value"] = value;
    h["t"] = e["t"];
    h["src"] = src;
    history_.push_back(h);
    save();
}

void Calibration::remove(const std::string& key, const std::string& src) {
    if (!data_.find(key)) return;
    Json o = Json::object();
    for (const auto& [k, e] : data_.as_object())
        if (k != key) o[k] = e;
    data_ = o;
    Json h = Json::object();
    h["key"] = key;
    h["value"] = Json();
    h["t"] = now_iso();
    h["src"] = src;
    history_.push_back(h);
    save();
}

Json Calibration::entries() const { return data_; }

Json Calibration::as_dict() const {
    Json o = Json::object();
    for (const auto& [k, e] : data_.as_object()) o[k] = e["value"];
    return o;
}

void Calibration::save() const {
    if (path.empty()) return;
    fs::path p(path);
    if (p.has_parent_path()) fs::create_directories(p.parent_path());
    Json d = Json::object();
    d["board"] = board;
    d["values"] = data_;
    Json h = Json::array();
    const auto& ha = history_.as_array();
    std::size_t from = ha.size() > 500 ? ha.size() - 500 : 0;
    for (std::size_t i = from; i < ha.size(); ++i) h.push_back(ha[i]);
    d["history"] = h;
    d.save(path, 1);
}

}  // namespace afe
