// lang.hpp - localization (SOFTWARE_PLAN.md section 7, S6).
//
// Files: shared/lang/<code>.json, UTF-8:
//   {"lang": "ru", "name": "Русский", "decimal": ",", "plural": "ru",
//    "texts": {"key": "text with {0} and {1:.3f}", "plural.key": {"one": .., "few": .., "many": .., "other": ..}}}
// English (en.json) is the reference and the fallback of every other language. A
// translation may reorder the placeholders.
//
// Two kinds of keys:
//   - UI keys, used as tr("menu.file") in the code (check_lang.py: no missing, no unused keys);
//   - data texts, which the core, the prototype and the data files produce in English:
//       limit.<id>                 limit description (shared/limits, synthesized from the JSON copy)
//       proc.<pid>.title / proc.<pid>.<step>.title / .text / .confirm / .m.<key>   procedure texts
//       core.*                     English patterns of results, notes and prompts (en.json)
//     They are translated by their English text: tx("lock time, 50 cycles (P6)"), or for a
//     core.* pattern such as "{0} point(s) skipped by the operator" by matching it, so
//     results written by the Python prototype translate too.
//
// Numbers in translated texts use the language's decimal separator. Result data (CSV,
// JSON) and the report's raw tables stay invariant (".").
//
//   afe::Lang ru = afe::Lang::load("ru");
//   ru.tr("dlg.ok");                                 // "ОК"
//   ru.tr("status.reqs", {310});                     // "310 запр./с"
//   ru.tr_n("log.rows", 21, {21});                   // plural form for 21
//   ru.tx("lock time, 50 cycles (P6)");              // procedure step title
#pragma once
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <variant>
#include <vector>

#include "afe/json.hpp"

namespace afe {

// one placeholder value
struct Arg {
    std::variant<std::string, double, long long> v;
    Arg(const char* s) : v(std::string(s)) {}
    Arg(std::string s) : v(std::move(s)) {}
    Arg(double d) : v(d) {}
    Arg(float f) : v(static_cast<double>(f)) {}
    Arg(int i) : v(static_cast<long long>(i)) {}
    Arg(unsigned i) : v(static_cast<long long>(i)) {}
    Arg(long i) : v(static_cast<long long>(i)) {}
    Arg(long long i) : v(i) {}
    Arg(unsigned long i) : v(static_cast<long long>(i)) {}
    Arg(unsigned long long i) : v(static_cast<long long>(i)) {}
};
using Args_ = std::vector<Arg>;

class Lang {
public:
    // code: "en", "ru", ... or "qps" (pseudo-language: accented, about 30 % longer, in
    // brackets, generated from English; for layout checks). dir: shared/lang.
    static Lang load(const std::string& code, const std::string& dir = "");
    static std::vector<std::pair<std::string, std::string>> available(const std::string& dir = "");   // code, name

    std::string code = "en", name = "English";
    char decimal = '.';

    // UI key; missing everywhere -> the key itself (and it is recorded)
    std::string tr(const std::string& key, const Args_& args = {}) const;
    // plural form chosen by n (CLDR one / few / many / other for en, ru)
    std::string tr_n(const std::string& key, double n, const Args_& args = {}) const;
    bool has(const std::string& key) const;
    // data text by its English text (exact, then the core.* patterns); unknown -> unchanged
    std::string tx(const std::string& english) const;
    // "a; b; c" note lists of procedure steps: each part separately
    std::string tx_list(const std::string& english, const std::string& sep = "; ") const;
    // number with the language's decimal separator
    std::string num(double v, int prec) const;
    std::string fmt_g(double v, int prec = 6) const;   // %g style
    // replace '.' between digits by the decimal separator (for texts formatted elsewhere)
    std::string localize_numbers(const std::string& s) const;

    std::string help_dir() const;   // shared/lang/<code>/help (English for qps / missing pages: help_file())
    std::string help_file(const std::string& page) const;   // the page in this language, else English; "" none
    std::vector<std::string> missing() const;               // keys looked up but not found (also in English)
    std::vector<std::string> fallbacks() const;             // keys answered from English

    // all keys of this language's own file and of English (check tools, tests)
    const std::map<std::string, Json>& own() const { return texts_; }
    const std::map<std::string, Json>& english() const { return *en_; }

private:
    std::string dir_;
    std::string plural_ = "en";
    std::map<std::string, Json> texts_;               // this language
    std::shared_ptr<std::map<std::string, Json>> en_;   // English (+ data keys)
    struct Pattern {
        std::string key;
        std::vector<std::string> lits;   // literal parts between placeholders
        std::vector<int> idx;            // placeholder index after each literal (-1 at the end)
    };
    std::shared_ptr<std::vector<Pattern>> patterns_;
    std::shared_ptr<std::map<std::string, std::string>> by_text_;   // English text -> key
    bool pseudo_ = false;
    mutable std::shared_ptr<std::mutex> m_ = std::make_shared<std::mutex>();
    mutable std::set<std::string> missing_, fallbacks_;

    const Json* find(const std::string& key) const;   // own, else English (recorded)
    std::string format(const std::string& pattern, const Args_& args) const;
    std::string plural_form(double n) const;
    std::string pseudo(const std::string& s) const;
};

// the UI's current language (thread-safe swap; the reports take a Lang explicitly)
std::shared_ptr<const Lang> current_lang();
void set_current_lang(std::shared_ptr<const Lang> l);
inline std::string tr(const std::string& key, const Args_& args = {}) { return current_lang()->tr(key, args); }
inline std::string tr_n(const std::string& key, double n, const Args_& args = {}) { return current_lang()->tr_n(key, n, args); }
inline std::string tx(const std::string& english) { return current_lang()->tx(english); }

std::string lang_dir();   // <Software>/shared/lang

}  // namespace afe
