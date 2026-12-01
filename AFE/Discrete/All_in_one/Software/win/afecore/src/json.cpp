// json.cpp - see json.hpp
#include "afe/json.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>

namespace afe {

namespace {
const char* type_name(Json::Type t) {
    switch (t) {
    case Json::Type::Null: return "null";
    case Json::Type::Bool: return "bool";
    case Json::Type::Int: return "int";
    case Json::Type::Double: return "double";
    case Json::Type::String: return "string";
    case Json::Type::Array: return "array";
    case Json::Type::Object: return "object";
    }
    return "?";
}
[[noreturn]] void bad(const char* want, Json::Type got) {
    throw JsonError(std::string("JSON: ") + want + " expected, " + type_name(got) + " found");
}

class Parser {
public:
    explicit Parser(std::string_view s) : s_(s) {}
    Json run() {
        Json v = value();
        ws();
        if (p_ != s_.size()) fail("trailing characters");
        return v;
    }

private:
    [[noreturn]] void fail(const char* what) {
        throw JsonError("JSON parse error at offset " + std::to_string(p_) + ": " + what);
    }
    void ws() {
        while (p_ < s_.size() && (s_[p_] == ' ' || s_[p_] == '\n' || s_[p_] == '\r' || s_[p_] == '\t')) ++p_;
    }
    bool lit(const char* w) {
        std::size_t n = std::strlen(w);
        if (s_.substr(p_, n) == w) { p_ += n; return true; }
        return false;
    }
    Json value() {
        ws();
        if (p_ >= s_.size()) fail("unexpected end");
        char c = s_[p_];
        if (c == '{') return object();
        if (c == '[') return array();
        if (c == '"') return Json(string());
        if (lit("true")) return Json(true);
        if (lit("false")) return Json(false);
        if (lit("null")) return Json();
        if (lit("NaN")) return Json(std::nan(""));
        if (lit("Infinity")) return Json(HUGE_VAL);
        if (lit("-Infinity")) return Json(-HUGE_VAL);
        return number();
    }
    Json number() {
        std::size_t b = p_;
        bool real = false;
        if (s_[p_] == '-') ++p_;
        while (p_ < s_.size()) {
            char c = s_[p_];
            if (c >= '0' && c <= '9') { ++p_; continue; }
            if (c == '.' || c == 'e' || c == 'E' || c == '+' || c == '-') { real = true; ++p_; continue; }
            break;
        }
        std::string t(s_.substr(b, p_ - b));
        if (t.empty() || t == "-") fail("bad value");
        try {
            if (!real) return Json(static_cast<long long>(std::stoll(t)));
        } catch (const std::out_of_range&) {
        }
        try {
            return Json(std::stod(t));
        } catch (...) {
            fail("bad number");
        }
    }
    unsigned hex4() {
        if (p_ + 4 > s_.size()) fail("bad \\u escape");
        unsigned v = 0;
        for (int i = 0; i < 4; ++i) {
            char c = s_[p_++];
            v <<= 4;
            if (c >= '0' && c <= '9') v |= unsigned(c - '0');
            else if (c >= 'a' && c <= 'f') v |= unsigned(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') v |= unsigned(c - 'A' + 10);
            else fail("bad \\u escape");
        }
        return v;
    }
    static void utf8(std::string& o, unsigned cp) {
        if (cp < 0x80) o += char(cp);
        else if (cp < 0x800) { o += char(0xC0 | (cp >> 6)); o += char(0x80 | (cp & 0x3F)); }
        else if (cp < 0x10000) { o += char(0xE0 | (cp >> 12)); o += char(0x80 | ((cp >> 6) & 0x3F)); o += char(0x80 | (cp & 0x3F)); }
        else { o += char(0xF0 | (cp >> 18)); o += char(0x80 | ((cp >> 12) & 0x3F)); o += char(0x80 | ((cp >> 6) & 0x3F)); o += char(0x80 | (cp & 0x3F)); }
    }
    std::string string() {
        ++p_;  // "
        std::string o;
        while (true) {
            if (p_ >= s_.size()) fail("unterminated string");
            char c = s_[p_++];
            if (c == '"') break;
            if (c != '\\') { o += c; continue; }
            if (p_ >= s_.size()) fail("bad escape");
            char e = s_[p_++];
            switch (e) {
            case '"': o += '"'; break;
            case '\\': o += '\\'; break;
            case '/': o += '/'; break;
            case 'b': o += '\b'; break;
            case 'f': o += '\f'; break;
            case 'n': o += '\n'; break;
            case 'r': o += '\r'; break;
            case 't': o += '\t'; break;
            case 'u': {
                unsigned cp = hex4();
                if (cp >= 0xD800 && cp < 0xDC00 && s_.substr(p_, 2) == "\\u") {
                    p_ += 2;
                    unsigned lo = hex4();
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                }
                utf8(o, cp);
                break;
            }
            default: fail("bad escape");
            }
        }
        return o;
    }
    Json array() {
        ++p_;
        Json::Array a;
        ws();
        if (p_ < s_.size() && s_[p_] == ']') { ++p_; return Json(std::move(a)); }
        while (true) {
            a.push_back(value());
            ws();
            if (p_ >= s_.size()) fail("unterminated array");
            if (s_[p_] == ',') { ++p_; continue; }
            if (s_[p_] == ']') { ++p_; break; }
            fail("',' or ']' expected");
        }
        return Json(std::move(a));
    }
    Json object() {
        ++p_;
        Json::Object o;
        ws();
        if (p_ < s_.size() && s_[p_] == '}') { ++p_; return Json(std::move(o)); }
        while (true) {
            ws();
            if (p_ >= s_.size() || s_[p_] != '"') fail("key expected");
            std::string k = string();
            ws();
            if (p_ >= s_.size() || s_[p_] != ':') fail("':' expected");
            ++p_;
            o.emplace_back(std::move(k), value());
            ws();
            if (p_ >= s_.size()) fail("unterminated object");
            if (s_[p_] == ',') { ++p_; continue; }
            if (s_[p_] == '}') { ++p_; break; }
            fail("',' or '}' expected");
        }
        return Json(std::move(o));
    }
    std::string_view s_;
    std::size_t p_ = 0;
};

void escape(std::string& out, const std::string& s) {
    out += '"';
    for (unsigned char c : s) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (c < 0x20) {
                char b[8];
                std::snprintf(b, sizeof b, "\\u%04x", c);
                out += b;
            } else {
                out += char(c);
            }
        }
    }
    out += '"';
}
}  // namespace

Json Json::parse(std::string_view text) { return Parser(text).run(); }

Json Json::load(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) throw JsonError("cannot open " + path);
    std::ostringstream ss;
    ss << f.rdbuf();
    return parse(ss.str());
}

void Json::save(const std::string& path, int indent) const {
    std::ofstream f(path, std::ios::binary);
    if (!f) throw JsonError("cannot write " + path);
    f << dump(indent) << "\n";
}

bool Json::as_bool() const {
    if (t_ == Type::Bool) return b_;
    if (t_ == Type::Int) return i_ != 0;
    bad("bool", t_);
}
std::int64_t Json::as_int() const {
    if (t_ == Type::Int) return i_;
    if (t_ == Type::Double) return static_cast<std::int64_t>(d_);
    if (t_ == Type::Bool) return b_ ? 1 : 0;
    bad("int", t_);
}
double Json::as_double() const {
    if (t_ == Type::Double) return d_;
    if (t_ == Type::Int) return static_cast<double>(i_);
    if (t_ == Type::Bool) return b_ ? 1.0 : 0.0;
    bad("number", t_);
}
const std::string& Json::as_string() const {
    if (t_ != Type::String) bad("string", t_);
    return s_;
}
const Json::Array& Json::as_array() const {
    if (t_ != Type::Array) bad("array", t_);
    return *a_;
}
Json::Array& Json::as_array() {
    if (t_ != Type::Array) bad("array", t_);
    unshare();
    return *a_;
}
const Json::Object& Json::as_object() const {
    if (t_ != Type::Object) bad("object", t_);
    return *o_;
}
Json::Object& Json::as_object() {
    if (t_ != Type::Object) bad("object", t_);
    unshare();
    return *o_;
}
void Json::unshare() {
    if (a_ && a_.use_count() > 1) a_ = std::make_shared<Array>(*a_);
    if (o_ && o_.use_count() > 1) o_ = std::make_shared<Object>(*o_);
}

std::size_t Json::size() const {
    if (t_ == Type::Array) return a_->size();
    if (t_ == Type::Object) return o_->size();
    if (t_ == Type::Null) return 0;
    bad("array or object", t_);
}
void Json::push_back(Json v) {
    if (t_ == Type::Null) *this = array();
    as_array().push_back(std::move(v));
}
const Json* Json::find(std::string_view key) const {
    if (t_ != Type::Object) return nullptr;
    for (const auto& kv : *o_)
        if (kv.first == key) return &kv.second;
    return nullptr;
}
bool Json::contains(std::string_view key) const { return find(key) != nullptr; }
const Json& Json::operator[](std::string_view key) const {
    const Json* v = find(key);
    if (!v) throw JsonError("JSON: no key '" + std::string(key) + "'");
    return *v;
}
Json& Json::operator[](std::string_view key) {
    if (t_ == Type::Null) *this = object();
    auto& o = as_object();
    for (auto& kv : o)
        if (kv.first == key) return kv.second;
    o.emplace_back(std::string(key), Json());
    return o.back().second;
}
std::int64_t Json::get_int(std::string_view key, std::int64_t dflt) const {
    const Json* v = find(key);
    return v && v->is_number() ? v->as_int() : dflt;
}
double Json::get_double(std::string_view key, double dflt) const {
    const Json* v = find(key);
    return v && v->is_number() ? v->as_double() : dflt;
}
std::string Json::get_string(std::string_view key, const std::string& dflt) const {
    const Json* v = find(key);
    return v && v->is_string() ? v->as_string() : dflt;
}

bool Json::operator==(const Json& o) const {
    if (is_number() && o.is_number()) {
        if (t_ == Type::Int && o.t_ == Type::Int) return i_ == o.i_;
        return as_double() == o.as_double();
    }
    if (t_ != o.t_) return false;
    switch (t_) {
    case Type::Null: return true;
    case Type::Bool: return b_ == o.b_;
    case Type::String: return s_ == o.s_;
    case Type::Array: return *a_ == *o.a_;
    case Type::Object: return *o_ == *o.o_;
    default: return false;
    }
}

std::string Json::dump(int indent) const {
    std::string out;
    dump_to(out, indent, 0);
    return out;
}

void Json::dump_to(std::string& out, int indent, int level) const {
    auto nl = [&](int lv) {
        if (indent < 0) return;
        out += '\n';
        out.append(static_cast<std::size_t>(indent * lv), ' ');
    };
    switch (t_) {
    case Type::Null: out += "null"; break;
    case Type::Bool: out += b_ ? "true" : "false"; break;
    case Type::Int: out += std::to_string(i_); break;
    case Type::Double: {
        if (std::isnan(d_)) { out += "NaN"; break; }
        if (std::isinf(d_)) { out += d_ > 0 ? "Infinity" : "-Infinity"; break; }
        out += py_float_repr(d_);
        break;
    }
    case Type::String: escape(out, s_); break;
    case Type::Array: {
        out += '[';
        bool first = true;
        for (const auto& v : *a_) {
            if (!first) out += indent < 0 ? ", " : ",";
            first = false;
            nl(level + 1);
            v.dump_to(out, indent, level + 1);
        }
        if (!a_->empty()) nl(level);
        out += ']';
        break;
    }
    case Type::Object: {
        out += '{';
        bool first = true;
        for (const auto& kv : *o_) {
            if (!first) out += indent < 0 ? ", " : ",";
            first = false;
            nl(level + 1);
            escape(out, kv.first);
            out += ": ";
            kv.second.dump_to(out, indent, level + 1);
        }
        if (!o_->empty()) nl(level);
        out += '}';
        break;
    }
    }
}

std::string py_float_repr(double d) {
    if (std::isnan(d)) return "nan";
    if (std::isinf(d)) return d > 0 ? "inf" : "-inf";
    // shortest digits that round-trip, then Python's repr layout (fixed for 1e-4 <= |d| < 1e16)
    char c[40];
    for (int p = 1; p <= 17; ++p) {
        std::snprintf(c, sizeof c, "%.*e", p - 1, d);
        if (std::strtod(c, nullptr) == d) break;
    }
    std::string m(c);
    bool neg = m[0] == '-';
    if (neg) m.erase(0, 1);
    auto epos = m.find('e');
    int e = std::atoi(m.c_str() + epos + 1);
    std::string digits;
    for (std::size_t i = 0; i < epos; ++i)
        if (m[i] != '.') digits += m[i];
    while (digits.size() > 1 && digits.back() == '0') digits.pop_back();
    std::string out;
    if (-4 <= e && e < 16) {
        if (e >= 0) {
            std::string ip = digits.substr(0, std::min<std::size_t>(digits.size(), static_cast<std::size_t>(e) + 1));
            while (ip.size() < static_cast<std::size_t>(e) + 1) ip += '0';
            std::string fp = digits.size() > static_cast<std::size_t>(e) + 1 ? digits.substr(static_cast<std::size_t>(e) + 1) : "0";
            out = ip + "." + fp;
        } else {
            out = "0." + std::string(static_cast<std::size_t>(-e - 1), '0') + digits;
        }
    } else {
        char ex[16];
        std::snprintf(ex, sizeof ex, "e%c%02d", e < 0 ? '-' : '+', e < 0 ? -e : e);
        out = digits.substr(0, 1) + (digits.size() > 1 ? "." + digits.substr(1) : "") + ex;
    }
    return (neg ? "-" : "") + out;
}

std::string to_hex(const std::vector<std::uint8_t>& data) {
    static const char* d = "0123456789abcdef";
    std::string s;
    s.reserve(data.size() * 2);
    for (auto b : data) { s += d[b >> 4]; s += d[b & 15]; }
    return s;
}

std::vector<std::uint8_t> from_hex(std::string_view hex) {
    auto nib = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    if (hex.size() % 2) throw JsonError("odd hex string");
    std::vector<std::uint8_t> out(hex.size() / 2);
    for (std::size_t i = 0; i < out.size(); ++i) {
        int h = nib(hex[2 * i]), l = nib(hex[2 * i + 1]);
        if (h < 0 || l < 0) throw JsonError("bad hex digit");
        out[i] = static_cast<std::uint8_t>(h << 4 | l);
    }
    return out;
}

}  // namespace afe
