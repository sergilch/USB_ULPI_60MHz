// functions.hpp - the automatic functions of one board (sweeps.py), the cross-block
// tests (cross.py), the register functions (general.py) and the action registry the
// procedures use (procedure.py ACTIONS).  Ports of the Python prototype, same sequences
// and numbers.
//
// Every function takes the Session and its keyword arguments as a JSON object, like the
// prototype's **kwargs (unknown keys throw std::invalid_argument), and returns a Result:
//
//   auto r = afe::fn::squelch_sweep(s, afe::kw({{"start", 800}, {"stop", 2600}, {"step", 25}}));
//   auto r = afe::run_action(s, "squelch_sweep", args);     // by name (procedures, CLI)
#pragma once
#include <functional>
#include <initializer_list>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "afe/results.hpp"
#include "afe/rxdecode.hpp"
#include "afe/session.hpp"

namespace afe {

// a wrong keyword argument (the prototype's TypeError)
class ArgumentError : public std::invalid_argument {
public:
    using std::invalid_argument::invalid_argument;
};

// keyword arguments: kw({{"start", 800}, {"apply", true}})
Json kw(std::initializer_list<std::pair<const char*, Json>> items = {});

// reads keyword arguments with defaults; check() throws on keys nobody read
class Args {
public:
    Args(const Json& args, std::string func);
    bool has(const std::string& k) const;
    int i(const std::string& k, int dflt);
    double d(const std::string& k, double dflt);
    bool b(const std::string& k, bool dflt);
    std::string s(const std::string& k, const std::string& dflt);
    std::optional<double> od(const std::string& k, std::optional<double> dflt = std::nullopt);
    std::optional<std::string> os(const std::string& k, std::optional<std::string> dflt = std::nullopt);
    std::vector<int> ilist(const std::string& k, std::vector<int> dflt);
    std::vector<double> dlist(const std::string& k, std::vector<double> dflt);
    std::vector<std::string> slist(const std::string& k, std::vector<std::string> dflt);
    Json raw(const std::string& k, Json dflt = Json());
    void check() const;

private:
    const Json* find(const std::string& k);
    Json args_;
    std::string func_;
    std::set<std::string> used_;
};

std::vector<int> py_range(int start, int stop, int step = 1);
Json int_list(const std::vector<int>& v);
Json double_list(const std::vector<double>& v);
Json str_list(const std::vector<std::string>& v);
rxdecode::Meta to_meta(const CaptureMeta& m);

namespace fn {

// ---------------------------------------------------------------- helpers (sweeps.py)
inline constexpr double TICK = 1 / 60e6;
inline constexpr double F_HS = 480e6;
struct Crossing {
    std::optional<double> x, slope;
};
Crossing crossing(const std::vector<double>& xs, const std::vector<double>& ys, double target);
std::pair<double, double> linfit(const std::vector<double>& xs, const std::vector<double>& ys);
Json stats(const std::vector<double>& v);   // {n, min, mean, max, std}
double tx_cycle_s(int pattern, int speed, int length, int gap, bool sync = true, const Bytes& user = {});
std::optional<std::vector<Bytes>> expected_packets(Session& s, const Json& expect);
double nominal_hs_mV(double code, int loads = 1);   // cross.py

// ---------------------------------------------------------------- TX
ResultPtr tx_preset(Session& s, const Json& args);        // T7  name
ResultPtr tx_dac(Session& s, const Json& args);           // T3  code, amp, expert
ResultPtr tx_amp_steps(Session& s, const Json& args);     // T8  amps, dwell, start, measure, what
// ---------------------------------------------------------------- RX
ResultPtr rx_counter_rates(Session& s, const Json& args); // X8  dwell
ResultPtr squelch_sweep(Session& s, const Json& args);    // X9  start stop step dwell amplitude_mV apply target_mV
ResultPtr disc_sweep(Session& s, const Json& args);       // X10
ResultPtr rx_capture_decode(Session& s, const Json& args);// X4/X5/X7/X12 trig pre expect verify timeout save_capture speed
ResultPtr rx_tap_sweep(Session& s, const Json& args);     // X1T taps expect pre apply
// ---------------------------------------------------------------- PLL
ResultPtr pll_vco_curve(Session& s, const Json& args);    // P5
ResultPtr pll_lock_stats(Session& s, const Json& args);   // P6
ResultPtr pll_reference_cases(Session& s, const Json& args); // P7
ResultPtr pll_phase_stats(Session& s, const Json& args);  // P8
ResultPtr pll_stability(Session& s, const Json& args);    // P9
// ---------------------------------------------------------------- CDR
ResultPtr cdr_freq_cal(Session& s, const Json& args);     // D5
ResultPtr cdr_tuning_curve(Session& s, const Json& args); // D6
ResultPtr cdr_packet_test(Session& s, const Json& args);  // D7
ResultPtr cdr_ber(Session& s, const Json& args);          // D8
ResultPtr cdr_bathtub(Session& s, const Json& args);      // D9
ResultPtr cdr_ext_data(Session& s, const Json& args);     // D10 (C++ only: not in the prototype)
// ---------------------------------------------------------------- cross-block (cross.py)
ResultPtr loopback(Session& s, const Json& args);         // X-1
ResultPtr squelch_matrix(Session& s, const Json& args);   // X-2
ResultPtr tx_rx_cdr(Session& s, const Json& args);        // X-3
ResultPtr pll_cdr(Session& s, const Json& args);          // X-4

}  // namespace fn

// ---------------------------------------------------------------- general.py (C8, R5, C12)
// differences as {block: [[reg, current, reference], ...]}
Json save_profile(Session& s, const std::vector<std::string>& names = {"TX", "RX", "PLL", "CDR"},
                  const std::string& path = "", const std::string& note = "");
Json load_profile(const std::string& path);
Json diff_profile(Session& s, const Json& prof);
Json apply_profile(Session& s, const Json& prof, const std::vector<std::string>& order = {"PLL", "CDR", "RX", "TX"});
Json reset_check(Session& s, std::vector<std::string> names = {});
Json integrity_check(Session& s, const Json* reference = nullptr, std::vector<std::string> names = {});

// Q4 (S6, C++ only): write the calibrated defaults of the board's calibration DB into the
// blocks (each selected in turn): RX V_SQ / V_DISC codes and TAP_S, PLL VTUNE_SET at
// 480 MHz, CDR V_A at 480 MHz and the IDELAY centre tap. A key the DB lacks is skipped.
// Rows: key, block, register, value; result "Q4" "calibrated defaults".
ResultPtr apply_calibration(Session& s, const std::vector<std::string>& blocks = {"RX", "PLL", "CDR"});

// ---------------------------------------------------------------- action registry (procedure.py)
using Action = std::function<ResultPtr(Session&, const Json&)>;
const std::map<std::string, Action>& actions();
ResultPtr run_action(Session& s, const std::string& name, const Json& args = Json::object());

}  // namespace afe
