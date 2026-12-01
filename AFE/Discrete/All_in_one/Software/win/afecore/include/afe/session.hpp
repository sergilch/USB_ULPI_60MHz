// session.hpp - one board on one link, with an operator (C4, C5, Q1, Q4); port of
// proto/afebench/session.py.
//
//   Session s(link, op, "AIO-001");
//   auto& rx = s.block<RxDriver>("RX");     // guided switch (C4) if another block is selected
//   s.cal.set("rx.sq_ratio", 0.094, "X9");
//
// Operators: ConsoleOperator (terminal), EmulatorOperator (flips the emulated switches,
// answers [M] readings from the emulator's truth table), ScriptOperator (fixed answers),
// ReplayOperator (the answers recorded in a golden file), RecordingOperator (wraps one
// and records its answers).
#pragma once
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "afe/blocks.hpp"
#include "afe/emulator.hpp"
#include "afe/results.hpp"
#include "afe/transport.hpp"

namespace afe {

class Cancelled : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

class Session;
class Bench;

class Operator {
public:
    virtual ~Operator() = default;
    virtual bool interactive() const { return false; }
    virtual void ask_switch(Session& s, const std::string& block) = 0;
    // an [M] reading on board `role` ("" = one board); nullopt = skipped
    virtual std::optional<double> measure(const std::string&, const std::string&, const std::string&,
                                          const std::string& = "") {
        return std::nullopt;
    }
    virtual bool confirm(const std::string&) { return true; }   // false = skip the step
    virtual void info(const std::string&) {}
};

class ConsoleOperator : public Operator {
public:
    ConsoleOperator(std::ostream& out = std::cerr, std::istream& in = std::cin) : out_(out), in_(in) {}
    bool interactive() const override { return true; }
    void ask_switch(Session& s, const std::string& block) override;
    std::optional<double> measure(const std::string& key, const std::string& prompt, const std::string& unit,
                                  const std::string& role = "") override;
    bool confirm(const std::string& text) override;
    void info(const std::string& text) override { out_ << text << "\n"; }

private:
    std::string line(const std::string& prompt);
    std::ostream& out_;
    std::istream& in_;
};

struct OpLog {
    std::string kind, a, b;
};

class EmulatorOperator : public Operator {
public:
    // boards by role ("A", "B"); readings "<key>@<role>" first, then "<key>" (the first board)
    explicit EmulatorOperator(std::map<std::string, emu::AioBoard*> boards, bool answer_manual = true);
    void ask_switch(Session& s, const std::string& block) override;
    std::optional<double> measure(const std::string& key, const std::string& prompt, const std::string& unit,
                                  const std::string& role = "") override;
    bool confirm(const std::string& text) override;
    void info(const std::string& text) override { log.push_back({"info", text, ""}); }
    emu::AioBoard& board_of(const Session& s);
    std::map<std::string, std::function<double()>> truth;   // extra / overriding answers
    bool answer_manual;
    std::vector<OpLog> log;

private:
    std::map<std::string, emu::AioBoard*> boards_;
    std::map<std::string, emu::Truth> per_role_;
    emu::Truth first_;
};

class ScriptOperator : public Operator {
public:
    explicit ScriptOperator(std::map<std::string, double> ans = {}, bool confirm_ans = true,
                            std::function<void(const std::string&)> on_sw = nullptr)
        : answers(std::move(ans)), confirm_answer(confirm_ans), on_switch(std::move(on_sw)) {}
    void ask_switch(Session&, const std::string& block) override {
        log.push_back({"switch", block, ""});
        if (on_switch) on_switch(block);
    }
    std::optional<double> measure(const std::string& key, const std::string&, const std::string&,
                                  const std::string& role = "") override;
    bool confirm(const std::string& text) override {
        log.push_back({"confirm", text, ""});
        return confirm_answer;
    }
    void info(const std::string& text) override { log.push_back({"info", text, ""}); }
    std::map<std::string, double> answers;
    bool confirm_answer;
    std::function<void(const std::string&)> on_switch;
    std::vector<OpLog> log;
};

// answers: the transcript's operator events ["o", "switch", block] | ["o", "measure", [key, value]]
// | ["o", "confirm", [text, bool]] (ReplayTransport::operator_answers)
class ReplayOperator : public Operator {
public:
    explicit ReplayOperator(std::vector<Json> answers) : answers_(std::move(answers)) {}
    void ask_switch(Session& s, const std::string& block) override;
    std::optional<double> measure(const std::string& key, const std::string& prompt, const std::string& unit,
                                  const std::string& role = "") override;
    bool confirm(const std::string& text) override;
    bool done() const { return pos_ == answers_.size(); }

private:
    const Json& next(const std::string& kind, const std::string& what);
    std::vector<Json> answers_;
    std::size_t pos_ = 0;
};

// records the inner operator's answers as transcript "o" events
class RecordingOperator : public Operator {
public:
    RecordingOperator(Operator& inner, RecordingTransport& rec) : inner_(inner), rec_(rec) {}
    bool interactive() const override { return inner_.interactive(); }
    void ask_switch(Session& s, const std::string& block) override;
    std::optional<double> measure(const std::string& key, const std::string& prompt, const std::string& unit,
                                  const std::string& role = "") override;
    bool confirm(const std::string& text) override;
    void info(const std::string& text) override { inner_.info(text); }

private:
    void note(const char* kind, Json answer);
    Operator& inner_;
    RecordingTransport& rec_;
};

class Session {
public:
    // outdir "" = results are not saved; caldir "" = in-memory calibration, nullopt = <outdir>/calib
    Session(Link& link, Operator& op, std::string serial = "A", std::string role = "A", std::string outdir = "results",
            std::optional<std::string> caldir = std::nullopt, const Limits* lim = nullptr, double switch_timeout = 120.0);

    Link& link;
    Operator* op;
    std::string serial, role, outdir;
    Limits own_limits;
    const Limits* limits;
    Calibration cal;
    double switch_timeout;
    std::vector<ResultPtr> results;
    Bench* bench = nullptr;
    std::string board_label;

    Clock& clock() { return link.clock(); }
    BlockDriver& driver(const std::string& name);
    template <class D>
    D& driver_as(const std::string& name) { return static_cast<D&>(driver(name)); }
    std::string current();
    BlockDriver& block(const std::string& name);
    template <class D>
    D& block(const std::string& name) { return static_cast<D&>(block(name)); }
    TxDriver& tx() { return block<TxDriver>("TX"); }
    RxDriver& rx() { return block<RxDriver>("RX"); }
    PllDriver& pll() { return block<PllDriver>("PLL"); }
    CdrDriver& cdr() { return block<CdrDriver>("CDR"); }
    std::optional<double> measure(const std::string& key, const std::string& prompt, const std::string& unit);
    ResultPtr new_result(const std::string& func, const std::string& title, std::optional<std::string> block = std::nullopt,
                         Json settings = Json::object(), std::vector<std::string> columns = {});
    std::optional<std::string> finish(Result& r, bool save = true);

private:
    std::map<std::string, std::unique_ptr<BlockDriver>> drivers_;
};

}  // namespace afe
