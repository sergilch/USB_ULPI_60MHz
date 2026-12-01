// bench.hpp - two boards on one cable (SOFTWARE_PLAN.md 1.3, C11, 3.8, 4.4); ports of
// proto/afebench/bench.py and cable.py.
//
//   afe::Bench bench(session_a, session_b, afe::kw({{"name", "USB-C 1 m"}}));
//   bench["A"].tx().start(...);     // the TX interlock (SR14) idles B's TX first
//   auto r = afe::cable::hs_capture(bench, afe::kw({{"tx", "A"}}));
//
// Every cable test takes the transmitting role "tx" ("A" or "B") in its arguments; the
// result goes into the receiving board's session (Y7: the host's).
#pragma once
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

#include "afe/emulator.hpp"
#include "afe/functions.hpp"
#include "afe/session.hpp"
#include "afe/transport.hpp"

namespace afe {

class InterlockError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

struct InterlockEvent {
    double t;
    std::string role, action;
};

class Bench {
public:
    static constexpr double SINGLE_S = 0.01;   // a single-shot TX is over after this
    static const std::vector<std::string>& roles();

    Bench(Session& a, Session& b, Json cable = Json::object());
    Bench(const Bench&) = delete;
    Bench& operator=(const Bench&) = delete;

    Session& operator[](const std::string& role);
    static std::string other(const std::string& role) { return role == "A" ? "B" : "A"; }
    bool tx_may_drive(const std::string& role);
    void interlock(const std::string& role);
    void all_idle();
    bool identify(const std::string& role, double seconds = 3.0);

    Json cable;   // {name, length_m, loss_db}
    std::vector<InterlockEvent> events;

private:
    std::map<std::string, Session*> s_;
};

// ---------------------------------------------------------------- C11 port map
struct PortInfo {
    std::string device, description, location, serial, adapter;
    int vid = 0, pid = 0;
};
std::vector<PortInfo> list_ports();   // COM ports with VID:PID and USB location (Windows; empty elsewhere)

class BoardMap {
public:
    explicit BoardMap(std::string path = "");
    void assign(const std::string& role, const std::string& port, const std::string& location = "",
                const std::string& serial = "");
    // {role: port device}, warnings
    std::pair<std::map<std::string, std::string>, std::vector<std::string>> resolve(const std::vector<PortInfo>& ports) const;
    std::string path;
    Json roles = Json::object();
};

// two emulated boards on one cable, one virtual clock (bench.emulated)
struct EmulatedBench {
    explicit EmulatedBench(emu::BoardParams pa = default_a(), emu::BoardParams pb = default_b(), emu::Cable cab = {},
                           std::string outdir = "", bool answer_manual = true);
    static emu::BoardParams default_a();
    static emu::BoardParams default_b();
    std::shared_ptr<VirtualClock> clock;
    emu::AioBoard a, b;
    std::shared_ptr<emu::Line> line;
    EmulatorTransport ta, tb;
    Link la, lb;
    EmulatorOperator op;
    Session sa, sb;
    Bench bench;
};

namespace cable {
ResultPtr hs_capture(Bench& b, const Json& args);    // Y1
ResultPtr hs_cdr(Bench& b, const Json& args);        // Y2
ResultPtr squelch_far(Bench& b, const Json& args);   // Y3
ResultPtr term_matrix(Bench& b, const Json& args);   // Y4
ResultPtr attach(Bench& b, const Json& args);        // Y5
ResultPtr fs_packets(Bench& b, const Json& args);    // Y6
ResultPtr chirp(Bench& b, const Json& args);         // Y7
ResultPtr soak(Bench& b, const Json& args);          // Y8

using Test = ResultPtr (*)(Bench&, const Json&);
struct TestInfo {
    Test fn;
    const char* title;
};
const std::map<std::string, TestInfo>& tests();
struct TestRun {
    std::string test, tx;
    ResultPtr result;
};
// Y9: every test in both directions; params: {test id: {args}}
std::vector<TestRun> run_all(Bench& b, const std::vector<std::string>& ids = {"Y1", "Y2", "Y3", "Y4", "Y5", "Y6", "Y7"},
                             const std::vector<std::string>& directions = {"A", "B"}, const Json& params = Json::object(),
                             const std::function<void(const std::string&, const std::string&)>& progress = nullptr);
// Y9 report: (path or "", text summary)
std::pair<std::string, std::string> report(Bench& b, const std::vector<TestRun>& runs, const std::string& outdir);
}  // namespace cable

}  // namespace afe
