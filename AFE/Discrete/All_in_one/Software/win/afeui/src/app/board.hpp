// board.hpp - one board connection behind an I/O worker (SOFTWARE_PLAN.md 4: no I/O on
// the UI thread).
//
//   BoardWorker w("A", /*threaded*/ true, "results");
//   w.connect_emulator(1);
//   w.post("TX preset", [](BoardCtx& c) { c.session->tx().preset("hs_test_j"); });
//   BoardSnapshot s = w.snapshot();       // UI: a copy, every frame
//
// The worker owns transport, Link, Session and the drivers; only its thread touches them.
// Jobs come from a two-priority queue (user commands before polls).  When idle it polls
// the block ID and the registers of the selected block every poll_interval (C3, C5).
// The UI sees a snapshot: link state, the selected block, every block's shadow registers
// with their time, link statistics, the operator prompt of a running function, errors.
//
// threaded = false: no thread; pump() runs the queued jobs and one poll in the caller
// (headless screenshots: deterministic, the emulator on its virtual clock).
#pragma once
#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "afe/lang.hpp"
#include "afe/blocks.hpp"
#include "afe/emulator.hpp"
#include "afe/protocol.hpp"
#include "afe/session.hpp"

namespace afeui {

using afe::tr;
using afe::tr_n;
using afe::tx;

struct LogEntry {
    double t = 0;       // board clock (s)
    char dir = 'I';     // W write, R read, D dump, E error, I info
    bool poll = false;  // made by the background poll
    std::string block;  // block selected at the time ("" unknown)
    std::string hex;    // the bytes
    std::string text;   // decoded meaning
};

struct RegShadow {
    std::uint32_t value = 0;
    double t = 0;
    bool valid = false;
};
using BlockShadow = std::map<std::string, RegShadow>;

struct Prompt {
    enum class Kind { None, Switch, Measure, Confirm } kind = Kind::None;
    int id = 0;
    std::string block, key, text, unit;
};

enum class LinkState { Closed, Opening, Open, Lost };
std::string link_state_name(LinkState s);

struct BoardSnapshot {
    std::string role, serial, port;
    double baud = 921600;
    LinkState link = LinkState::Closed;
    bool emulator = false;
    int emu_sw = 0;
    std::string block;   // selected block ("" unknown)
    std::map<std::string, BlockShadow> shadow;
    afe::LinkStats stats;
    double req_per_s = 0, polls_per_s = 0, t_now = 0;
    std::string busy;    // running user job ("" idle)
    double busy_s = 0;   // its run time so far (board clock)
    int queued = 0;
    Prompt prompt;
    std::string error;   // last error ("" none)
    int error_id = 0;    // increments with every new error
    std::optional<afe::LinkCheck> link_check;
    afe::Json cal;        // the session's calibration (as_dict)
    afe::Json integrity;  // C12: {"block": .., "diffs": [[reg, shadow, now], ..]} or null
    std::vector<std::uint8_t> tx_buffer;   // TX user buffer as loaded (write-only: the driver's copy, T2 / X7)
    long generation = 0;

    bool connected() const { return link == LinkState::Open; }
    bool live(const std::string& b) const { return connected() && block == b; }
    std::optional<std::uint32_t> reg(const std::string& b, const std::string& r) const;
    double age(const std::string& b) const;   // s since the newest shadow value; < 0 none
};

class BoardWorker;
class LogTransport;
class GuiOperator;

// worker-thread side
struct BoardCtx {
    BoardWorker& w;
    std::unique_ptr<afe::emu::AioBoard> board;   // emulated board (owned) or null
    std::unique_ptr<afe::Transport> raw;
    std::unique_ptr<LogTransport> lt;
    std::unique_ptr<afe::Link> link;
    std::unique_ptr<GuiOperator> op;
    std::unique_ptr<afe::Session> session;
    afe::Session& s() { return *session; }
    void info(const std::string& text);
    void result(const afe::ResultPtr& r);   // hand a result to the UI
    // the drivers' shadows into the snapshot
    void publish();
};

struct Connection {
    enum class Kind { None, Emulator, Serial, Tcp } kind = Kind::None;
    std::string port;   // COM7 / /dev/ttyUSB0 / host:port
    double baud = 921600;
    int seed = 1;
    double ppm = 0;
};

class BoardWorker {
public:
    using Job = std::function<void(BoardCtx&)>;

    BoardWorker(std::string role, bool threaded, std::string outdir = "", std::string caldir = "");
    ~BoardWorker();
    BoardWorker(const BoardWorker&) = delete;
    BoardWorker& operator=(const BoardWorker&) = delete;

    const std::string role;
    const bool threaded;

    void connect(const Connection& c);
    void disconnect();
    void set_serial(const std::string& serial);
    // user = true: before the polls and other background work
    void post(std::string what, Job job, bool user = true);
    BoardSnapshot snapshot() const;
    void cancel();                                      // the running job: Cancelled at its next wait
    void answer(int prompt_id, std::optional<double> value, bool ok);   // [M] reading / confirm
    void emu_switch(int sw);                            // flip the emulated switches (also while waiting)
    std::vector<afe::ResultPtr> take_results();
    std::vector<LogEntry> log_since(std::size_t& pos) const;   // pos: index of the next entry
    std::size_t log_size() const;
    void clear_log();
    void note(const std::string& text);   // an info line in the session log (any thread)
    void pump(int polls = 1);   // synchronous mode
    bool idle() const;

    std::atomic<double> poll_interval{0.2};
    std::atomic<bool> verify_writes{true};
    std::atomic<bool> auto_switch_emulator{true};   // the operator flips the emulated switches
    std::atomic<bool> emulator_answers{true};       // [M] readings from the emulator's truth table
    std::atomic<bool> link_check_on_connect{true};
    Connection connection() const;

private:
    friend struct BoardCtx;
    friend class GuiOperator;
    friend class LogTransport;
    struct Item {
        std::string what;
        Job job;
        bool user;
    };
    void run();
    void run_item(Item& it);
    void poll();
    void do_connect();
    void do_close(LinkState st);
    void set_error(const std::string& e);
    void add_log(LogEntry e);
    void on_id(const std::string& block);   // the ID read by the log transport
    void sleep_check();   // called from the board clock's sleep: cancel / switch requests
    std::optional<Item> next_item();

    std::string outdir_, caldir_;
    BoardCtx ctx_;
    mutable std::mutex m_;           // snapshot_, queue, results, log
    std::condition_variable cv_;     // queue / answers
    BoardSnapshot snap_;
    std::deque<Item> queue_;
    std::vector<afe::ResultPtr> results_;
    std::deque<LogEntry> log_;
    std::size_t log_base_ = 0;       // index of log_.front()
    std::thread th_;
    bool stop_ = false;
    std::atomic<bool> cancel_{false};
    std::atomic<int> emu_sw_req_{-1};
    Connection conn_;
    bool want_open_ = false;
    double last_poll_wall_ = -1, last_try_ = -1e9, poll_wall_prev_ = -1, last_wall_rate_ = 0;
    long last_reads_ = 0;
    int poll_errors_ = 0;
    std::optional<std::pair<int, std::optional<double>>> answer_;   // (prompt id, value)
    bool answer_ok_ = false;
    int prompt_seq_ = 0;
    bool in_poll_ = false;
    std::map<std::string, std::map<std::string, afe::Shadow>> carried_;   // shadows across reconnects
};

double wall_time();   // steady clock, s

}  // namespace afeui
