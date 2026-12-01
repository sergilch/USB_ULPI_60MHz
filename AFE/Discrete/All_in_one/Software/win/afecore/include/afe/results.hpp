// results.hpp - test limits (limits.py), Result objects (Q3) and the calibration
// database (Q4), ports of proto/afebench/limits.py and results.py.  Limits come from
// shared/json/aio_limits.json (generated from shared/limits/aio_limits.yaml).
#pragma once
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include "afe/json.hpp"

namespace afe {

inline constexpr const char* PASS = "pass";
inline constexpr const char* MARGINAL = "marginal";
inline constexpr const char* FAIL = "fail";
inline constexpr const char* INFO = "info";
inline constexpr const char* SKIPPED = "skipped";
int verdict_order(const std::string& v);   // fail 3, marginal 2, pass 1, info 0, other -1

class LimitError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

struct Limit {
    std::string id, desc, unit, kind, src;
    std::optional<double> min, max, exp_min, exp_max, typ;
    std::string verdict(std::optional<double> value) const;
    std::string window() const;
};

class Limits {
public:
    static Limits from_json(const Json& d);            // validated like limits.py
    static Limits load(const std::string& path = "");  // default: <Software>/shared/json/aio_limits.json
    const Limit* find(const std::string& id) const;
    const Limit& at(const std::string& id) const;      // throws std::out_of_range (KeyError)
    bool contains(const std::string& id) const { return find(id) != nullptr; }
    std::size_t size() const { return m_.size(); }

private:
    std::map<std::string, Limit> m_;
};

std::string software_dir();   // $AFE_SOFTWARE_DIR, else the repository's Software directory (compile time)
std::string now_iso();        // local time, seconds, with offset

class Result;
using ResultPtr = std::shared_ptr<Result>;

class Result {
public:
    Result(std::string func, std::string title, std::optional<std::string> block = std::nullopt,
           std::optional<std::string> board = std::nullopt, Json settings = Json::object(),
           std::vector<std::string> columns = {}, const Limits* limits = nullptr);

    std::string func, title;
    std::optional<std::string> block, board;
    Json settings;
    std::vector<std::string> columns;
    std::vector<Json::Array> rows;
    Json derived = Json::object();
    std::vector<Json> verdicts;   // {key, label, value, unit, verdict, window, src}
    std::vector<std::string> notes;
    std::vector<std::string> files;
    std::string t_start, t_end;
    const Limits* limits;
    std::vector<ResultPtr> sub;   // sub-results (X-1 inside Y1, ...)
    std::optional<std::string> path;
    // capture of X4 (for viewers)
    std::vector<std::uint32_t> words;
    Json meta = Json::object();

    void add(Json::Array values);
    std::vector<Json> column(const std::string& name) const;
    std::vector<double> column_d(const std::string& name) const;   // numbers only (null -> skipped)
    Json derive(const std::string& key, Json value);
    void note(const std::string& text) { notes.push_back(text); }
    std::string judge(const std::string& key, std::optional<double> value, const std::string& label = "");
    void add_verdict(const std::string& key, const std::string& label, Json value, const std::string& unit,
                     const std::string& verdict, const std::string& window, const std::string& src);
    std::string verdict() const;
    bool passed() const { return verdict() != FAIL; }

    Json to_dict() const;
    std::string save(const std::string& outdir, const std::string& stem = "");
    std::string summary() const;
};

// Python-like float formatting helpers used in texts
std::string fmt_g(double v, int prec = 6);   // "%.<prec>g"
std::string jsonable_text(const Json& v);     // str() of a value as Python prints it in summaries
std::string py_repr(const Json& v);           // repr(): {'k': 1, 's': 'x'}, [1, 2], None, True

class Calibration {
public:
    explicit Calibration(std::string path = "", std::string board = "A");
    static Calibration for_board(const std::string& caldir, const std::string& serial);
    Json get(const std::string& key) const;   // null when absent
    std::optional<double> get_double(const std::string& key) const;
    void set(const std::string& key, Json value, const std::string& src = "", const std::string& t = "");   // t: "" = now
    void remove(const std::string& key, const std::string& src = "");   // history keeps a null entry
    Json entries() const;   // {key: {value, t, src}}
    Json history() const { return history_; }
    Json as_dict() const;
    void save() const;
    std::string path, board;

private:
    Json data_ = Json::object();
    Json history_ = Json::array();
};

}  // namespace afe
