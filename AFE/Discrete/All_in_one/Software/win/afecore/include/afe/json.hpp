// json.hpp - small JSON value (parse / dump) for transcripts, golden data, results.
// Objects keep their insertion order (like Python dicts), integers stay exact.
#pragma once
#include <cstdint>
#include <initializer_list>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace afe {

class JsonError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

class Json {
public:
    enum class Type { Null, Bool, Int, Double, String, Array, Object };
    using Array = std::vector<Json>;
    using Object = std::vector<std::pair<std::string, Json>>;

    Json() = default;
    Json(std::nullptr_t) {}
    Json(bool b) : t_(Type::Bool), b_(b) {}
    Json(int v) : t_(Type::Int), i_(v) {}
    Json(unsigned v) : t_(Type::Int), i_(v) {}
    Json(long v) : t_(Type::Int), i_(v) {}
    Json(long long v) : t_(Type::Int), i_(v) {}
    Json(unsigned long v) : t_(Type::Int), i_(static_cast<std::int64_t>(v)) {}
    Json(unsigned long long v) : t_(Type::Int), i_(static_cast<std::int64_t>(v)) {}
    Json(double v) : t_(Type::Double), d_(v) {}
    Json(const char* s) : t_(Type::String), s_(s) {}
    Json(std::string s) : t_(Type::String), s_(std::move(s)) {}
    Json(std::string_view s) : t_(Type::String), s_(s) {}
    Json(Array a) : t_(Type::Array), a_(std::make_shared<Array>(std::move(a))) {}
    Json(Object o) : t_(Type::Object), o_(std::make_shared<Object>(std::move(o))) {}

    static Json array() { return Json(Array{}); }
    static Json object() { return Json(Object{}); }
    static Json parse(std::string_view text);
    static Json load(const std::string& path);   // throws JsonError
    void save(const std::string& path, int indent = 1) const;

    Type type() const { return t_; }
    bool is_null() const { return t_ == Type::Null; }
    bool is_bool() const { return t_ == Type::Bool; }
    bool is_number() const { return t_ == Type::Int || t_ == Type::Double; }
    bool is_int() const { return t_ == Type::Int; }
    bool is_string() const { return t_ == Type::String; }
    bool is_array() const { return t_ == Type::Array; }
    bool is_object() const { return t_ == Type::Object; }

    bool as_bool() const;
    std::int64_t as_int() const;
    double as_double() const;
    const std::string& as_string() const;
    const Array& as_array() const;
    Array& as_array();
    const Object& as_object() const;
    Object& as_object();

    // arrays
    std::size_t size() const;
    const Json& operator[](std::size_t i) const { return as_array().at(i); }
    Json& operator[](std::size_t i) { return as_array().at(i); }
    const Json& operator[](int i) const { return (*this)[static_cast<std::size_t>(i)]; }
    Json& operator[](int i) { return (*this)[static_cast<std::size_t>(i)]; }
    void push_back(Json v);
    // objects
    bool contains(std::string_view key) const;
    const Json& operator[](std::string_view key) const;   // throws on a missing key
    const Json& operator[](const char* key) const { return (*this)[std::string_view(key)]; }
    Json& operator[](std::string_view key);               // inserts null
    Json& operator[](const char* key) { return (*this)[std::string_view(key)]; }
    const Json* find(std::string_view key) const;
    // value or a default
    std::int64_t get_int(std::string_view key, std::int64_t dflt) const;
    double get_double(std::string_view key, double dflt) const;
    std::string get_string(std::string_view key, const std::string& dflt) const;

    std::string dump(int indent = -1) const;               // -1: compact
    bool operator==(const Json& o) const;
    bool operator!=(const Json& o) const { return !(*this == o); }

private:
    void dump_to(std::string& out, int indent, int level) const;
    void unshare();
    Type t_ = Type::Null;
    bool b_ = false;
    std::int64_t i_ = 0;
    double d_ = 0.0;
    std::string s_;
    std::shared_ptr<Array> a_;
    std::shared_ptr<Object> o_;
};

// helpers for byte strings in transcripts
std::string py_float_repr(double d);   // Python repr(float): 480000000.0, 1e+16, 1.5e-05, nan
std::string to_hex(const std::vector<std::uint8_t>& data);
std::vector<std::uint8_t> from_hex(std::string_view hex);

}  // namespace afe
