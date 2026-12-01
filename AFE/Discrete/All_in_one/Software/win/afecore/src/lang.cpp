// lang.cpp - see lang.hpp
#include "afe/lang.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <filesystem>

#include "afe/results.hpp"

namespace afe {

namespace fs = std::filesystem;

namespace {

std::string trim(const std::string& s) {
    auto a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return {};
    auto b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

// collapse runs of white space (YAML folded texts, multi-line step texts)
std::string squeeze(const std::string& s) {
    std::string o;
    bool sp = false;
    for (char c : trim(s)) {
        bool w = c == ' ' || c == '\t' || c == '\r' || c == '\n';
        if (w) {
            sp = true;
            continue;
        }
        if (sp && !o.empty()) o += ' ';
        sp = false;
        o += c;
    }
    return o;
}

// no word to translate: identifiers, register names, numbers and units only
// ("TX.STATUS {'MMCM_LOCKED': 1}", "DP (J)", "480 MHz"); mirrored by technical() in
// shared/check_lang.py
bool technical(const std::string& t) {
    static const char* units[] = {"ms", "us", "ns", "ps", "Hz", "kHz", "MHz", "GHz", "mV", "mA", "uA", "dB", "dBm", "ppm", "ohm", "pF", "nF", "Bd"};
    auto alpha = [](char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'); };
    auto ident = [](char c) { return c == '_' || (c >= '0' && c <= '9'); };
    std::size_t i = 0;
    while (i < t.size()) {
        if (t[i] == '{' && i + 1 < t.size() && t[i + 1] >= '0' && t[i + 1] <= '9') {   // a placeholder
            auto e = t.find('}', i);
            i = e == std::string::npos ? t.size() : e + 1;
            continue;
        }
        if (!alpha(t[i])) {
            ++i;
            continue;
        }
        std::size_t a = i;
        while (i < t.size() && alpha(t[i])) ++i;
        if ((a > 0 && ident(t[a - 1])) || (i < t.size() && ident(t[i]))) continue;   // part of an identifier
        std::string w = t.substr(a, i - a);
        if (w.size() < 2 || std::any_of(std::begin(units), std::end(units), [&](const char* u) { return w == u; })) continue;
        if (std::any_of(w.begin() + 1, w.end(), [](char c) { return c >= 'a' && c <= 'z'; })) return false;
    }
    return true;
}

bool has_placeholder(const std::string& s) {
    for (std::size_t i = 0; i + 1 < s.size(); ++i)
        if (s[i] == '{' && s[i + 1] >= '0' && s[i + 1] <= '9') return true;
    return false;
}

// the English data keys synthesized from the JSON copies of the limits and procedures
void add_data_keys(std::map<std::string, Json>& en) {
    std::string base = software_dir() + "/shared/json";
    try {
        Json lim = Json::load(base + "/aio_limits.json");
        for (const auto& [id, v] : lim["limits"].as_object())
            if (const Json* d = v.find("desc"); d && d->is_string()) en["limit." + id] = squeeze(d->as_string());
    } catch (const std::exception&) {
    }
    std::error_code ec;
    for (const auto& f : fs::directory_iterator(base + "/procedures", ec)) {
        if (f.path().extension() != ".json") continue;
        try {
            Json p = Json::load(f.path().string());
            std::string pid = p["id"].as_string();
            if (const Json* t = p.find("title"); t && t->is_string()) en["proc." + pid + ".title"] = squeeze(t->as_string());
            for (const auto& st : p["steps"].as_array()) {
                std::string k = "proc." + pid + "." + st["id"].as_string();
                for (const char* f2 : {"title", "text", "confirm"})
                    if (const Json* t = st.find(f2); t && t->is_string() && !trim(t->as_string()).empty())
                        en[k + "." + f2] = squeeze(t->as_string());
                if (const Json* ms = st.find("measure"); ms && ms->is_array())
                    for (const auto& m : ms->as_array())
                        if (const Json* pr = m.find("prompt"); pr && pr->is_string())
                            en[k + ".m." + m["key"].as_string()] = squeeze(pr->as_string());
            }
        } catch (const std::exception&) {
        }
    }
}

std::map<std::string, Json> load_texts(const std::string& path, Json* meta) {
    std::map<std::string, Json> out;
    Json j = Json::load(path);
    if (meta) *meta = j;
    if (const Json* t = j.find("texts"); t && t->is_object())
        for (const auto& [k, v] : t->as_object()) out[k] = v;
    return out;
}

// UTF-8 accented replacements of the pseudo-language
const char* accent(char c) {
    switch (c) {
    case 'a': return "\xc3\xa1";
    case 'e': return "\xc3\xa9";
    case 'i': return "\xc3\xad";
    case 'o': return "\xc3\xb6";
    case 'u': return "\xc3\xbc";
    case 'c': return "\xc3\xa7";
    case 'n': return "\xc3\xb1";
    case 'y': return "\xc3\xbd";
    case 'A': return "\xc3\x85";
    case 'E': return "\xc3\x89";
    case 'I': return "\xc3\x8d";
    case 'O': return "\xc3\x96";
    case 'U': return "\xc3\x9c";
    case 'C': return "\xc3\x87";
    case 'N': return "\xc3\x91";
    default: return nullptr;
    }
}

}  // namespace

std::string lang_dir() { return software_dir() + "/shared/lang"; }

Lang Lang::load(const std::string& code, const std::string& dir) {
    Lang l;
    l.dir_ = dir.empty() ? lang_dir() : dir;
    l.en_ = std::make_shared<std::map<std::string, Json>>();
    Json meta;
    *l.en_ = load_texts(l.dir_ + "/en.json", nullptr);
    add_data_keys(*l.en_);
    // English text -> key, and the patterns with placeholders (data texts only)
    l.by_text_ = std::make_shared<std::map<std::string, std::string>>();
    l.patterns_ = std::make_shared<std::vector<Pattern>>();
    for (const auto& [k, v] : *l.en_) {
        if (!v.is_string()) continue;
        bool data = k.rfind("limit.", 0) == 0 || k.rfind("proc.", 0) == 0 || k.rfind("core.", 0) == 0;
        if (!data) continue;
        const std::string& t = v.as_string();
        if (!has_placeholder(t)) {
            l.by_text_->emplace(squeeze(t), k);
            continue;
        }
        Pattern p;
        p.key = k;
        std::string lit;
        for (std::size_t i = 0; i < t.size(); ++i) {
            if (t[i] == '{' && i + 1 < t.size() && t[i + 1] >= '0' && t[i + 1] <= '9') {
                auto e = t.find('}', i);
                if (e == std::string::npos) break;
                p.lits.push_back(lit);
                p.idx.push_back(std::atoi(t.c_str() + i + 1));
                lit.clear();
                i = e;
            } else {
                lit += t[i];
            }
        }
        p.lits.push_back(lit);
        p.idx.push_back(-1);
        l.patterns_->push_back(std::move(p));
    }
    // more literal text first: the most specific pattern wins
    std::stable_sort(l.patterns_->begin(), l.patterns_->end(), [](const Pattern& a, const Pattern& b) {
        std::size_t la = 0, lb = 0;
        for (const auto& s : a.lits) la += s.size();
        for (const auto& s : b.lits) lb += s.size();
        return la > lb;
    });
    l.code = code;
    if (code == "en") {
        l.texts_ = *l.en_;
        meta = Json::load(l.dir_ + "/en.json");
    } else if (code == "qps") {
        l.pseudo_ = true;
        l.name = "Pseudo";
        return l;
    } else {
        l.texts_ = load_texts(l.dir_ + "/" + code + ".json", &meta);
    }
    l.name = meta.get_string("name", code);
    std::string dec = meta.get_string("decimal", ".");
    l.decimal = dec.empty() ? '.' : dec[0];
    l.plural_ = meta.get_string("plural", code);
    return l;
}

std::vector<std::pair<std::string, std::string>> Lang::available(const std::string& dir) {
    std::vector<std::pair<std::string, std::string>> out;
    std::error_code ec;
    for (const auto& f : fs::directory_iterator(dir.empty() ? lang_dir() : dir, ec)) {
        if (f.path().extension() != ".json") continue;
        try {
            Json j = Json::load(f.path().string());
            out.emplace_back(j.get_string("lang", f.path().stem().string()), j.get_string("name", f.path().stem().string()));
        } catch (const std::exception&) {
        }
    }
    std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.first == "en" || (b.first != "en" && a.first < b.first); });
    return out;
}

const Json* Lang::find(const std::string& key) const {
    auto it = texts_.find(key);
    if (it != texts_.end()) return &it->second;
    auto e = en_ ? en_->find(key) : std::map<std::string, Json>::const_iterator();
    if (en_ && e != en_->end()) {
        if (code != "en" && !pseudo_) {
            std::lock_guard<std::mutex> lk(*m_);
            fallbacks_.insert(key);
        }
        return &e->second;
    }
    std::lock_guard<std::mutex> lk(*m_);
    missing_.insert(key);
    return nullptr;
}

bool Lang::has(const std::string& key) const { return texts_.count(key) || (en_ && en_->count(key)); }

std::string Lang::plural_form(double n) const {
    double ip;
    bool integer = std::modf(n, &ip) == 0.0;
    long long i = static_cast<long long>(std::llabs(static_cast<long long>(ip)));
    if (plural_ == "ru" || plural_ == "uk" || plural_ == "be") {
        if (!integer) return "other";
        if (i % 10 == 1 && i % 100 != 11) return "one";
        if (i % 10 >= 2 && i % 10 <= 4 && (i % 100 < 12 || i % 100 > 14)) return "few";
        return "many";
    }
    return integer && i == 1 ? "one" : "other";
}

std::string Lang::pseudo(const std::string& s) const {
    std::string o = "[";
    std::size_t letters = 0;
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '{') {   // keep placeholders
            auto e = s.find('}', i);
            if (e != std::string::npos) {
                o += s.substr(i, e - i + 1);
                i = e;
                continue;
            }
        }
        const char* a = accent(s[i]);
        o += a ? a : std::string(1, s[i]);
        if (std::isalpha(static_cast<unsigned char>(s[i]))) ++letters;
    }
    if (letters) o += " " + std::string((letters * 3 + 9) / 10, '~');
    return o + "]";
}

std::string Lang::format(const std::string& p, const Args_& args) const {
    std::string o;
    for (std::size_t i = 0; i < p.size(); ++i) {
        char c = p[i];
        if (c == '{' && i + 1 < p.size() && p[i + 1] == '{') {
            o += '{';
            ++i;
            continue;
        }
        if (c == '}' && i + 1 < p.size() && p[i + 1] == '}') {
            o += '}';
            ++i;
            continue;
        }
        if (c != '{' || i + 1 >= p.size() || p[i + 1] < '0' || p[i + 1] > '9') {
            o += c;
            continue;
        }
        auto e = p.find('}', i);
        if (e == std::string::npos) {
            o += p.substr(i);
            break;
        }
        std::string ph = p.substr(i + 1, e - i - 1);
        i = e;
        auto colon = ph.find(':');
        std::size_t n = static_cast<std::size_t>(std::atoi(ph.c_str()));
        std::string spec = colon == std::string::npos ? "" : ph.substr(colon + 1);
        if (n >= args.size()) {
            o += "{" + ph + "}";
            continue;
        }
        int prec = -1;
        char type = 0;
        if (!spec.empty()) {
            std::size_t k = 0;
            if (spec[0] == '.') {
                prec = std::atoi(spec.c_str() + 1);
                k = 1;
                while (k < spec.size() && std::isdigit(static_cast<unsigned char>(spec[k]))) ++k;
            }
            if (k < spec.size()) type = spec[k];
        }
        const Arg& a = args[n];
        char buf[64];
        if (const auto* s = std::get_if<std::string>(&a.v)) {
            o += *s;
        } else if (const auto* ll = std::get_if<long long>(&a.v)) {
            if (type == 'x' || type == 'X') {
                std::snprintf(buf, sizeof buf, type == 'x' ? "%llx" : "%llX", *ll);
                o += buf;
            } else if (type == 'f' || type == 'g' || type == 'e') {
                o += type == 'f' ? num(static_cast<double>(*ll), prec < 0 ? 6 : prec) : fmt_g(static_cast<double>(*ll), prec < 0 ? 6 : prec);
            } else {
                std::snprintf(buf, sizeof buf, "%lld", *ll);
                o += buf;
            }
        } else {
            double d = std::get<double>(a.v);
            if (type == 'f') o += num(d, prec < 0 ? 6 : prec);
            else if (type == 'g') o += fmt_g(d, prec < 0 ? 6 : prec);
            else if (type == 'e') {
                std::snprintf(buf, sizeof buf, "%.*e", prec < 0 ? 6 : prec, d);
                o += localize_numbers(buf);
            } else if (type == 'd') {
                std::snprintf(buf, sizeof buf, "%.0f", d);
                o += buf;
            } else {
                o += localize_numbers(py_float_repr(d));
            }
        }
    }
    return o;
}

std::string Lang::tr(const std::string& key, const Args_& args) const {
    const Json* j = find(key);
    if (!j) return key;
    std::string p;
    if (j->is_string()) p = j->as_string();
    else if (j->is_object()) p = j->get_string("other", j->get_string("many", ""));
    return format(pseudo_ ? pseudo(p) : p, args);
}

std::string Lang::tr_n(const std::string& key, double n, const Args_& args) const {
    const Json* j = find(key);
    if (!j) return key;
    std::string p;
    if (j->is_object()) {
        // the form of this language, unless the text came from English
        bool own = texts_.count(key) && !pseudo_;
        std::string form = own ? plural_form(n) : (n == 1.0 ? "one" : "other");
        p = j->get_string(form, j->get_string("other", j->get_string("many", "")));
    } else if (j->is_string()) {
        p = j->as_string();
    }
    return format(pseudo_ ? pseudo(p) : p, args);
}

std::string Lang::tx(const std::string& english) const {
    std::string t = squeeze(english);
    if (t.empty() || !by_text_ || technical(t)) return english;
    if (auto it = by_text_->find(t); it != by_text_->end()) return tr(it->second);
    for (const auto& p : *patterns_) {
        // anchored match of the literal parts; each placeholder takes at least one character
        if (t.compare(0, p.lits[0].size(), p.lits[0]) != 0) continue;
        std::size_t pos = p.lits[0].size();
        Args_ caps;
        std::vector<std::pair<int, std::string>> got;
        bool ok = true;
        for (std::size_t k = 1; k < p.lits.size() && ok; ++k) {
            const std::string& lit = p.lits[k];
            std::size_t f;
            if (k + 1 == p.lits.size()) {   // the last literal ends the text
                if (t.size() < pos + 1 + lit.size() || t.compare(t.size() - lit.size(), lit.size(), lit) != 0) {
                    ok = false;
                    break;
                }
                f = t.size() - lit.size();
            } else {
                f = lit.empty() ? std::string::npos : t.find(lit, pos + 1);
                if (f == std::string::npos) {
                    ok = false;
                    break;
                }
            }
            got.emplace_back(p.idx[k - 1], t.substr(pos, f - pos));
            pos = f + lit.size();
        }
        if (!ok || pos != t.size()) continue;
        int maxi = -1;
        for (const auto& g : got) maxi = std::max(maxi, g.first);
        std::vector<Arg> a(static_cast<std::size_t>(maxi + 1), Arg(""));
        // a generic core.fmt.* pattern ("{0}, {1}") joins texts: translate each part
        bool generic = p.key.rfind("core.fmt.", 0) == 0;
        for (const auto& g : got) a[static_cast<std::size_t>(g.first)] = Arg(generic ? tx(g.second) : localize_numbers(g.second));
        return tr(p.key, a);
    }
    if (code != "en") {
        std::lock_guard<std::mutex> lk(*m_);
        missing_.insert("text:" + t);
    }
    return pseudo_ ? pseudo(english) : english;
}

std::string Lang::tx_list(const std::string& english, const std::string& sep) const {
    std::string o;
    std::size_t a = 0;
    while (true) {
        auto b = english.find(sep, a);
        o += tx(english.substr(a, b == std::string::npos ? std::string::npos : b - a));
        if (b == std::string::npos) break;
        o += sep;
        a = b + sep.size();
    }
    return o;
}

std::string Lang::num(double v, int prec) const {
    char buf[64];
    std::snprintf(buf, sizeof buf, "%.*f", prec, v);
    std::string s = buf;
    if (decimal != '.') std::replace(s.begin(), s.end(), '.', decimal);
    return s;
}

std::string Lang::fmt_g(double v, int prec) const {
    char buf[64];
    std::snprintf(buf, sizeof buf, "%.*g", prec, v);
    return localize_numbers(buf);
}

std::string Lang::localize_numbers(const std::string& s) const {
    if (decimal == '.') return s;
    // a number is digits '.' digits, not after a letter ("v1.2", "D5.1") and not a
    // dotted sequence ("1.2.3", section numbers with two points)
    auto dig = [](char c) { return std::isdigit(static_cast<unsigned char>(c)) != 0; };
    auto word = [](char c) { return std::isalpha(static_cast<unsigned char>(c)) || c == '_'; };
    std::string o = s;
    std::size_t i = 0;
    while (i < o.size()) {
        if (!dig(o[i])) {
            ++i;
            continue;
        }
        std::size_t a = i;
        while (i < o.size() && (dig(o[i]) || (o[i] == '.' && i + 1 < o.size() && dig(o[i + 1])))) ++i;
        std::size_t dots = static_cast<std::size_t>(std::count(o.begin() + static_cast<std::ptrdiff_t>(a), o.begin() + static_cast<std::ptrdiff_t>(i), '.'));
        bool glued = a > 0 && word(o[a - 1]);
        if (dots == 1 && !glued) std::replace(o.begin() + static_cast<std::ptrdiff_t>(a), o.begin() + static_cast<std::ptrdiff_t>(i), '.', decimal);
    }
    return o;
}

std::string Lang::help_dir() const { return dir_ + "/" + code + "/help"; }

std::string Lang::help_file(const std::string& page) const {
    std::error_code ec;
    for (const std::string& c : {code, std::string("en")}) {
        fs::path p = fs::path(dir_) / c / "help" / (page + ".md");
        if (fs::exists(p, ec)) return p.string();
    }
    return {};
}

std::vector<std::string> Lang::missing() const {
    std::lock_guard<std::mutex> lk(*m_);
    return {missing_.begin(), missing_.end()};
}

std::vector<std::string> Lang::fallbacks() const {
    std::lock_guard<std::mutex> lk(*m_);
    return {fallbacks_.begin(), fallbacks_.end()};
}

// ---------------------------------------------------------------- current language
namespace {
std::mutex g_cur_m;
std::shared_ptr<const Lang> g_cur;
}  // namespace

std::shared_ptr<const Lang> current_lang() {
    std::lock_guard<std::mutex> lk(g_cur_m);
    if (!g_cur) {
        try {
            g_cur = std::make_shared<const Lang>(Lang::load("en"));
        } catch (const std::exception&) {
            g_cur = std::make_shared<const Lang>();
        }
    }
    return g_cur;
}

void set_current_lang(std::shared_ptr<const Lang> l) {
    std::lock_guard<std::mutex> lk(g_cur_m);
    g_cur = std::move(l);
}

}  // namespace afe
