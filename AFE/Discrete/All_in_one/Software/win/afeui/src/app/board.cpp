// board.cpp - see board.hpp
#include "app/board.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>

#include "afe/regmap.hpp"
#include "app/actionlog.hpp"

namespace afeui {

double wall_time() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

std::string link_state_name(LinkState s) {
    switch (s) {
    case LinkState::Closed: return tr("link.closed");
    case LinkState::Opening: return tr("link.opening");
    case LinkState::Open: return tr("link.open");
    case LinkState::Lost: return tr("link.lost");
    }
    return "?";
}

std::optional<std::uint32_t> BoardSnapshot::reg(const std::string& b, const std::string& r) const {
    auto bi = shadow.find(b);
    if (bi == shadow.end()) return std::nullopt;
    auto ri = bi->second.find(r);
    if (ri == bi->second.end() || !ri->second.valid) return std::nullopt;
    return ri->second.value;
}

double BoardSnapshot::age(const std::string& b) const {
    auto bi = shadow.find(b);
    if (bi == shadow.end()) return -1;
    double newest = -1;
    for (const auto& [n, v] : bi->second)
        if (v.valid) newest = std::max(newest, v.t);
    return newest < 0 ? -1 : std::max(0.0, t_now - newest);
}

namespace {
std::string hex2(std::uint8_t b) {
    char t[4];
    std::snprintf(t, sizeof t, "%02X", b);
    return t;
}
std::string hexs(const afe::Bytes& d, std::size_t max = 48) {
    std::string s;
    for (std::size_t i = 0; i < d.size() && i < max; ++i) {
        if (i) s += ' ';
        s += hex2(d[i]);
    }
    if (d.size() > max) s += " ...";
    return s;
}
std::string reg_text(const afe::regmap::Block* b, std::uint8_t addr) {
    if (!b) return "?";
    auto [r, k] = afe::regmap::at(*b, addr);
    if (!r) return std::string(b->name) + ".?";
    std::string s = std::string(b->name) + "." + std::string(r->name);
    if (r->nbytes() > 1) s += ".b" + std::to_string(k);
    return s;
}
}  // namespace

// ====================================================================== LogTransport
// Logs every transaction (C9) and decodes it: W addr data, R addr -> value, D off n.
// Its clock checks the cancel flag and the switch requests in every sleep, so every
// wait of a function (dwell, switch prompt, capture) can be cancelled.
class LogTransport : public afe::Transport {
public:
    LogTransport(afe::Transport& inner, BoardWorker& w) : inner_(inner), w_(w), clock_(*this) {}
    void write(const afe::Bytes& data) override {
        parse_out(data);
        inner_.write(data);
    }
    afe::Bytes read(std::size_t n, double timeout) override {
        afe::Bytes r = inner_.read(n, timeout);
        parse_in(r);
        if (r.size() < n) {
            LogEntry e = entry('E');
            e.text = tr("log.timeout", {r.size(), n});
            w_.add_log(std::move(e));
        }
        return r;
    }
    void flush_input() override {
        inner_.flush_input();
        expect_.clear();
        dump_left_ = 0;
    }
    void close() override { inner_.close(); }
    afe::Clock& clock() override { return clock_; }
    std::string name() const override { return inner_.name(); }
    double baud() const override { return inner_.baud(); }
    const afe::regmap::Block* block = nullptr;   // from the last ID read

private:
    class CClock : public afe::Clock {
    public:
        explicit CClock(LogTransport& t) : t_(t) {}
        double now() const override { return t_.inner_.clock().now(); }
        void sleep(double dt) override {
            afe::Clock& c = t_.inner_.clock();
            if (c.is_virtual()) {
                t_.w_.sleep_check();
                c.sleep(dt);
                return;
            }
            while (dt > 0) {   // real time: in slices, so Cancel works during long dwells
                t_.w_.sleep_check();
                double s = std::min(dt, 0.05);
                c.sleep(s);
                dt -= s;
            }
        }
        bool is_virtual() const override { return t_.inner_.clock().is_virtual(); }

    private:
        LogTransport& t_;
    };
    struct Expect {
        std::uint8_t addr;
    };
    LogEntry entry(char dir) const {
        LogEntry e;
        e.t = inner_.clock().now();
        e.dir = dir;
        e.poll = w_.in_poll_;
        e.block = block ? std::string(block->name) : "";
        return e;
    }
    void parse_out(const afe::Bytes& d) {
        for (std::size_t i = 0; i < d.size();) {
            std::uint8_t c = d[i];
            if (c == afe::Link::READ && i + 1 < d.size()) {
                expect_.push_back({d[i + 1]});
                i += 2;
            } else if (c == afe::Link::WRITE && i + 2 < d.size()) {
                LogEntry e = entry('W');
                e.hex = "W " + hex2(d[i + 1]) + " " + hex2(d[i + 2]);
                e.text = reg_text(block, d[i + 1]) + " = " + hex2(d[i + 2]) + "h";
                w_.add_log(std::move(e));
                i += 3;
            } else if (c == afe::Link::DUMP && i + 4 < d.size()) {
                unsigned off = d[i + 1] | (d[i + 2] << 8), n = d[i + 3] | (d[i + 4] << 8);
                LogEntry e = entry('D');
                e.hex = "D " + hex2(d[i + 1]) + " " + hex2(d[i + 2]) + " " + hex2(d[i + 3]) + " " + hex2(d[i + 4]);
                e.text = tr("log.dump", {off, off + n - 1});
                w_.add_log(std::move(e));
                dump_left_ += 4u * n;
                i += 5;
            } else if (c == afe::regmap::protocol::CMD_SELECT && i + 2 < d.size() &&
                       d[i + 1] == afe::regmap::protocol::SELECT_MAGIC) {
                std::string target = "SW1:SW0";
                for (const char* n : {"TX", "RX", "PLL", "CDR"})
                    if (d[i + 2] == afe::regmap::protocol::SELECT_BASE + afe::regmap::block(n).sw) target = n;
                LogEntry e = entry('W');
                e.hex = "S " + hex2(d[i + 1]) + " " + hex2(d[i + 2]);
                e.text = tr("log.select", {target});
                w_.add_log(std::move(e));
                i += 3;
            } else {
                LogEntry e = entry('E');
                e.hex = hexs(afe::Bytes(d.begin() + static_cast<long>(i), d.end()));
                e.text = tr("log.unframed");
                w_.add_log(std::move(e));
                break;
            }
        }
    }
    void parse_in(const afe::Bytes& r) {
        std::size_t i = 0;
        // reads are answered in order; a dump's words come after the reads sent before it
        while (i < r.size() && !expect_.empty()) {
            Expect x = expect_.front();
            expect_.pop_front();
            std::uint8_t v = r[i++];
            if (x.addr == 0) {
                block = afe::regmap::block_by_id(v);
                w_.on_id(block ? std::string(block->name) : "");
            }
            LogEntry e = entry('R');
            e.hex = "R " + hex2(x.addr) + " > " + hex2(v);
            e.text = x.addr == 0 ? std::string("ID = '") + (v >= 32 && v < 127 ? static_cast<char>(v) : '?') + "'"
                                 : reg_text(block, x.addr) + " = " + hex2(v) + "h";
            w_.add_log(std::move(e));
        }
        if (i < r.size()) {
            std::size_t k = std::min<std::size_t>(r.size() - i, dump_left_);
            dump_left_ -= k;
            if (k == 0) {
                LogEntry e = entry('E');
                e.hex = hexs(afe::Bytes(r.begin() + static_cast<long>(i), r.end()));
                e.text = tr("log.unexpected");
                w_.add_log(std::move(e));
            }
        }
    }

    afe::Transport& inner_;
    BoardWorker& w_;
    CClock clock_;
    std::deque<Expect> expect_;
    std::size_t dump_left_ = 0;
};

// ====================================================================== GuiOperator
// Switch prompts become a dialog (C4) that closes when the ID matches; [M] readings and
// confirmations wait for the UI's answer.  Emulated boards: switches flipped and readings
// answered from the emulator's truth table (options), so every function runs unattended.
class GuiOperator : public afe::Operator {
public:
    GuiOperator(BoardWorker& w, afe::emu::AioBoard* board) : w_(w), board_(board) {
        if (board_) emu_ = std::make_unique<afe::EmulatorOperator>(std::map<std::string, afe::emu::AioBoard*>{{w.role, board_}});
    }
    bool interactive() const override { return true; }
    void ask_switch(afe::Session& s, const std::string& block) override {
        (void)s;
        const auto& b = afe::regmap::block(block);
        {
            std::lock_guard<std::mutex> lk(w_.m_);
            w_.snap_.prompt = Prompt{Prompt::Kind::Switch, ++w_.prompt_seq_, block, "",
                                     tr("prompt.switch", {std::to_string(b.sw >> 1) + std::to_string(b.sw & 1), block}),
                                     ""};
            w_.snap_.generation++;
        }
        if (board_ && w_.auto_switch_emulator) board_->set_switches(b.sw);
    }
    std::optional<double> measure(const std::string& key, const std::string& prompt, const std::string& unit,
                                  const std::string& role) override {
        if (emu_ && (w_.emulator_answers || !w_.threaded)) return emu_->measure(key, prompt, unit, role.empty() ? w_.role : role);
        if (!w_.threaded) return std::nullopt;
        auto a = wait(Prompt::Kind::Measure, key, prompt, unit);
        return a.second;
    }
    bool confirm(const std::string& text) override {
        if (!w_.threaded || (emu_ && w_.emulator_answers)) return true;
        return wait(Prompt::Kind::Confirm, "", text, "").first;
    }
    void info(const std::string& text) override {
        LogEntry e;
        e.dir = 'I';
        e.text = text;
        e.t = w_.ctx_.raw ? w_.ctx_.raw->clock().now() : 0;
        w_.add_log(std::move(e));
    }

private:
    std::pair<bool, std::optional<double>> wait(Prompt::Kind k, const std::string& key, const std::string& text,
                                                const std::string& unit) {
        std::unique_lock<std::mutex> lk(w_.m_);
        int id = ++w_.prompt_seq_;
        w_.snap_.prompt = Prompt{k, id, "", key, text, unit};
        w_.snap_.generation++;
        w_.answer_.reset();
        while (true) {
            if (w_.cancel_) {
                w_.snap_.prompt = Prompt{};
                throw afe::Cancelled("cancelled at: " + text);
            }
            if (w_.answer_ && w_.answer_->first == id) {
                auto v = w_.answer_->second;
                bool ok = w_.answer_ok_;
                w_.answer_.reset();
                w_.snap_.prompt = Prompt{};
                w_.snap_.generation++;
                if (k == Prompt::Kind::Measure && !ok) throw afe::Cancelled("cancelled at: " + text);
                return {ok, v};
            }
            w_.cv_.wait_for(lk, std::chrono::milliseconds(50));
        }
    }
    BoardWorker& w_;
    afe::emu::AioBoard* board_;
    std::unique_ptr<afe::EmulatorOperator> emu_;
};

// ====================================================================== BoardCtx
void BoardCtx::info(const std::string& text) {
    if (op) op->info(text);
}

void BoardCtx::result(const afe::ResultPtr& r) {
    if (!r) return;
    std::lock_guard<std::mutex> lk(w.m_);
    w.results_.push_back(r);
}

void BoardCtx::publish() {
    std::map<std::string, BlockShadow> sh;
    if (session) {
        for (const char* b : afe::emu::AioBoard::ORDER) {
            BlockShadow& bs = sh[b];
            for (const auto& [name, v] : session->driver(b).shadow()) bs[name] = RegShadow{v.value, v.t, true};
        }
    }
    std::vector<std::uint8_t> txbuf;
    if (session) txbuf = session->driver_as<afe::TxDriver>("TX").user_buffer;
    std::lock_guard<std::mutex> lk(w.m_);
    w.snap_.shadow = std::move(sh);
    w.snap_.tx_buffer = std::move(txbuf);
    if (link) w.snap_.stats = link->stats();
    if (session) w.snap_.cal = session->cal.as_dict();
    if (raw) w.snap_.t_now = raw->clock().now();
    w.snap_.emu_sw = board ? board->sw : 0;
    w.snap_.generation++;
}

// ====================================================================== BoardWorker
BoardWorker::BoardWorker(std::string r, bool thr, std::string outdir, std::string caldir)
    : role(std::move(r)), threaded(thr), outdir_(std::move(outdir)), caldir_(std::move(caldir)), ctx_{*this, {}, {}, {}, {}, {}, {}} {
    snap_.role = role;
    snap_.serial = role == "A" ? "AIO-A" : "AIO-B";
    snap_.integrity = afe::Json();
    if (threaded) th_ = std::thread([this] { run(); });
}

BoardWorker::~BoardWorker() {
    {
        std::lock_guard<std::mutex> lk(m_);
        stop_ = true;
    }
    cancel_ = true;
    cv_.notify_all();
    if (th_.joinable()) th_.join();
    do_close(LinkState::Closed);
}

Connection BoardWorker::connection() const {
    std::lock_guard<std::mutex> lk(m_);
    return conn_;
}

void BoardWorker::connect(const Connection& c) {
    post("connect", [c](BoardCtx& x) {
        x.w.do_close(LinkState::Closed);
        {
            std::lock_guard<std::mutex> lk(x.w.m_);
            x.w.conn_ = c;
            x.w.want_open_ = true;
        }
        x.w.do_connect();
    });
}

void BoardWorker::disconnect() {
    post("disconnect", [](BoardCtx& x) {
        {
            std::lock_guard<std::mutex> lk(x.w.m_);
            x.w.want_open_ = false;
        }
        x.w.do_close(LinkState::Closed);
    });
}

void BoardWorker::set_serial(const std::string& serial) {
    {
        std::lock_guard<std::mutex> lk(m_);
        snap_.serial = serial;
        snap_.generation++;
    }
    post("serial", [serial](BoardCtx& x) {
        if (!x.session) return;
        x.session->serial = serial;
        x.session->board_label = serial + " (" + x.w.role + ")";
        if (!x.w.caldir_.empty()) x.session->cal = afe::Calibration::for_board(x.w.caldir_, serial);
    }, false);
}

void BoardWorker::post(std::string what, Job job, bool user) {
    {
        std::lock_guard<std::mutex> lk(m_);
        Item it{std::move(what), std::move(job), user};
        if (user) {
            auto pos = std::find_if(queue_.begin(), queue_.end(), [](const Item& i) { return !i.user; });
            queue_.insert(pos, std::move(it));
        } else {
            queue_.push_back(std::move(it));
        }
        snap_.queued = static_cast<int>(queue_.size());
        snap_.generation++;
    }
    cv_.notify_all();
}

BoardSnapshot BoardWorker::snapshot() const {
    std::lock_guard<std::mutex> lk(m_);
    return snap_;
}

void BoardWorker::cancel() {
    cancel_ = true;
    cv_.notify_all();
}

void BoardWorker::answer(int prompt_id, std::optional<double> value, bool ok) {
    {
        std::lock_guard<std::mutex> lk(m_);
        answer_ = std::make_pair(prompt_id, value);
        answer_ok_ = ok;
    }
    cv_.notify_all();
}

void BoardWorker::emu_switch(int sw) {
    emu_sw_req_ = sw;
    post("switches", [](BoardCtx& x) { x.w.sleep_check(); }, true);
}

std::vector<afe::ResultPtr> BoardWorker::take_results() {
    std::lock_guard<std::mutex> lk(m_);
    std::vector<afe::ResultPtr> r;
    r.swap(results_);
    return r;
}

std::vector<LogEntry> BoardWorker::log_since(std::size_t& pos) const {
    std::lock_guard<std::mutex> lk(m_);
    std::vector<LogEntry> out;
    if (pos < log_base_) pos = log_base_;
    for (std::size_t i = pos - log_base_; i < log_.size(); ++i) out.push_back(log_[i]);
    pos = log_base_ + log_.size();
    return out;
}

std::size_t BoardWorker::log_size() const {
    std::lock_guard<std::mutex> lk(m_);
    return log_base_ + log_.size();
}

void BoardWorker::clear_log() {
    std::lock_guard<std::mutex> lk(m_);
    log_base_ += log_.size();
    log_.clear();
}

void BoardWorker::note(const std::string& text) {
    LogEntry e;
    {
        std::lock_guard<std::mutex> lk(m_);
        if (!log_.empty()) e.t = log_.back().t;   // the board clock is the worker's
    }
    e.text = text;
    add_log(std::move(e));
}

void BoardWorker::add_log(LogEntry e) {
    std::lock_guard<std::mutex> lk(m_);
    log_.push_back(std::move(e));
    constexpr std::size_t MAX = 50000;
    while (log_.size() > MAX) {
        log_.pop_front();
        ++log_base_;
    }
}

void BoardWorker::on_id(const std::string& block) {
    std::lock_guard<std::mutex> lk(m_);
    if (snap_.block != block) snap_.generation++;
    snap_.block = block;
    if (snap_.prompt.kind == Prompt::Kind::Switch && snap_.prompt.block == block) snap_.prompt = Prompt{};
}

void BoardWorker::set_error(const std::string& e) {
    actionlog::write("error", role + ": " + e);
    std::lock_guard<std::mutex> lk(m_);
    snap_.error = e;
    snap_.error_id++;
    snap_.generation++;
    LogEntry l;
    l.dir = 'E';
    l.text = e;
    l.t = snap_.t_now;
    log_.push_back(std::move(l));
}

void BoardWorker::sleep_check() {
    int sw = emu_sw_req_.exchange(-1);
    if (sw >= 0 && ctx_.board) ctx_.board->set_switches(sw);
    if (ctx_.raw) {
        std::lock_guard<std::mutex> lk(m_);
        snap_.t_now = ctx_.raw->clock().now();
    }
    if (cancel_ && !in_poll_) throw afe::Cancelled("cancelled");
}

bool BoardWorker::idle() const {
    std::lock_guard<std::mutex> lk(m_);
    return queue_.empty() && snap_.busy.empty();
}

std::optional<BoardWorker::Item> BoardWorker::next_item() {
    std::lock_guard<std::mutex> lk(m_);
    if (queue_.empty()) return std::nullopt;
    Item it = std::move(queue_.front());
    queue_.pop_front();
    snap_.queued = static_cast<int>(queue_.size());
    return it;
}

void BoardWorker::run_item(Item& it) {
    cancel_ = false;
    double t0 = ctx_.raw ? ctx_.raw->clock().now() : 0;
    if (it.user) {
        actionlog::write("job", role + ": " + it.what);
        std::lock_guard<std::mutex> lk(m_);
        snap_.busy = it.what;
        snap_.busy_s = 0;
        snap_.generation++;
    }
    try {
        it.job(ctx_);
    } catch (const afe::Cancelled&) {
        set_error(tr("err.cancelled", {it.what}));
        if (ctx_.session) {   // never leave a TX driving after an abort (SR14)
            try {
                if (ctx_.link->read_id() == afe::regmap::block("TX").id) ctx_.session->driver_as<afe::TxDriver>("TX").idle();
            } catch (const std::exception&) {
            }
        }
    } catch (const afe::BlockMismatch& e) {
        set_error(it.what + ": " + e.what());
    } catch (const afe::LinkError& e) {
        set_error(tr("err.link", {it.what, e.what()}));
    } catch (const afe::TransportError& e) {
        set_error(it.what + ": " + e.what());
        if (conn_.kind != Connection::Kind::Emulator) do_close(LinkState::Lost);
    } catch (const std::exception& e) {
        set_error(it.what + ": " + e.what());
    }
    cancel_ = false;
    {
        std::lock_guard<std::mutex> lk(m_);
        if (snap_.prompt.kind == Prompt::Kind::Switch) snap_.prompt = Prompt{};
        snap_.busy.clear();
        snap_.busy_s = ctx_.raw ? ctx_.raw->clock().now() - t0 : 0;
    }
    if (it.user) actionlog::write("job end", role + ": " + it.what);
    if (ctx_.session) ctx_.publish();
}

void BoardWorker::run() {
    while (true) {
        {
            std::unique_lock<std::mutex> lk(m_);
            double wait = poll_interval.load();
            if (last_poll_wall_ >= 0) wait = std::max(0.0, last_poll_wall_ + poll_interval.load() - wall_time());
            cv_.wait_for(lk, std::chrono::duration<double>(wait), [this] { return stop_ || !queue_.empty(); });
            if (stop_) return;
        }
        if (auto it = next_item()) {
            run_item(*it);
            continue;
        }
        if (last_poll_wall_ < 0 || wall_time() >= last_poll_wall_ + poll_interval.load()) {
            last_poll_wall_ = wall_time();
            poll();
        }
    }
}

void BoardWorker::pump(int polls) {
    while (auto it = next_item()) run_item(*it);
    for (int i = 0; i < polls; ++i) poll();
}

void BoardWorker::poll() {
    if (!ctx_.session) {
        bool retry = false;
        {
            std::lock_guard<std::mutex> lk(m_);
            retry = want_open_ && snap_.link == LinkState::Lost && wall_time() - last_try_ > 1.0;
        }
        if (retry) {   // C2: reconnect after the cable was unplugged
            last_try_ = wall_time();
            try {
                do_connect();
            } catch (const std::exception&) {
                do_close(LinkState::Lost);
            }
        }
        return;
    }
    in_poll_ = true;
    try {
        if (ctx_.board) {   // the emulated board runs on: real time (threaded) or one poll interval
            double now = wall_time();
            double dt = threaded ? (poll_wall_prev_ < 0 ? 0 : std::min(0.5, now - poll_wall_prev_)) : poll_interval.load();
            poll_wall_prev_ = now;
            ctx_.raw->clock().sleep(dt);
            sleep_check();
        }
        std::uint8_t id = ctx_.link->read_id();
        const auto* b = afe::regmap::block_by_id(id);
        if (b) ctx_.session->driver(std::string(b->name)).read();
        double wnow = threaded ? wall_time() : ctx_.raw->clock().now();
        long reads = ctx_.link->stats().reads;
        {
            std::lock_guard<std::mutex> lk(m_);
            if (poll_wall_prev_ >= 0 && wnow > last_wall_rate_) {
                double dt = wnow - last_wall_rate_;
                if (last_wall_rate_ > 0 && dt > 0) {
                    snap_.req_per_s = static_cast<double>(reads - last_reads_) / dt;
                    snap_.polls_per_s = 1.0 / dt;
                }
            }
            last_wall_rate_ = wnow;
            last_reads_ = reads;
        }
        poll_errors_ = 0;
        ctx_.publish();
    } catch (const afe::Cancelled&) {
    } catch (const std::exception& e) {
        in_poll_ = false;
        if (++poll_errors_ >= 3 && conn_.kind != Connection::Kind::Emulator) {
            set_error(tr("err.link_lost", {e.what()}));
            do_close(LinkState::Lost);
        } else if (poll_errors_ == 1) {
            try {
                ctx_.link->resync();
            } catch (const std::exception&) {
            }
        }
    }
    in_poll_ = false;
}

void BoardWorker::do_close(LinkState st) {
    actionlog::write("link", role + ": closed (" + std::to_string(static_cast<int>(st)) + ")");
    if (ctx_.session) {   // keep the shadows for C5 and the integrity check (C12)
        carried_.clear();
        for (const char* b : afe::emu::AioBoard::ORDER) carried_[b] = ctx_.session->driver(b).shadow();
    }
    ctx_.session.reset();
    ctx_.op.reset();
    ctx_.link.reset();
    ctx_.lt.reset();
    if (ctx_.raw) {
        try {
            ctx_.raw->close();
        } catch (const std::exception&) {
        }
    }
    ctx_.raw.reset();
    ctx_.board.reset();
    std::lock_guard<std::mutex> lk(m_);
    snap_.link = st;
    if (st == LinkState::Closed) snap_.block.clear();
    snap_.prompt = Prompt{};
    snap_.generation++;
}

void BoardWorker::do_connect() {
    actionlog::write("link", role + ": connecting");
    Connection c;
    std::string serial;
    {
        std::lock_guard<std::mutex> lk(m_);
        c = conn_;
        serial = snap_.serial;
        snap_.port = c.kind == Connection::Kind::Emulator ? tr("link.emulator") : c.port;
        snap_.baud = c.baud;
        snap_.emulator = c.kind == Connection::Kind::Emulator;
        snap_.link = LinkState::Opening;
        snap_.generation++;
    }
    try {
        switch (c.kind) {
        case Connection::Kind::Emulator: {
            afe::emu::BoardParams p;
            p.seed = static_cast<std::uint64_t>(c.seed);
            p.clk_ppm = c.ppm;
            ctx_.board = std::make_unique<afe::emu::AioBoard>(0, p, "EMU-" + role, c.baud);
            ctx_.raw = std::make_unique<afe::EmulatorTransport>(*ctx_.board, c.baud);
            break;
        }
        case Connection::Kind::Serial:
            ctx_.raw = std::make_unique<afe::SerialTransport>(c.port, c.baud);
            break;
        case Connection::Kind::Tcp: {
            auto colon = c.port.rfind(':');
            if (colon == std::string::npos) throw afe::TransportError(tr("err.tcp_address"));
            ctx_.raw = std::make_unique<afe::TcpTransport>(c.port.substr(0, colon), std::stoi(c.port.substr(colon + 1)), c.baud);
            break;
        }
        case Connection::Kind::None:
            throw afe::TransportError(tr("err.no_connection"));
        }
        ctx_.lt = std::make_unique<LogTransport>(*ctx_.raw, *this);
        ctx_.link = std::make_unique<afe::Link>(*ctx_.lt);
        ctx_.op = std::make_unique<GuiOperator>(*this, ctx_.board.get());
        std::optional<std::string> cal;
        if (!caldir_.empty()) cal = caldir_;
        else cal = std::string();
        ctx_.session = std::make_unique<afe::Session>(*ctx_.link, *ctx_.op, serial, role, outdir_, cal);
        ctx_.session->board_label = serial + " (" + role + ")";
        std::uint8_t id = ctx_.link->resync();
        const auto* b = afe::regmap::block_by_id(id);
        if (link_check_on_connect) {   // C7
            auto lc = ctx_.link->link_check(c.kind == Connection::Kind::Emulator ? 200 : 1000);
            std::lock_guard<std::mutex> lk(m_);
            snap_.link_check = lc;
        }
        // C12: compare the RW registers of the selected block with the shadow of the last connection
        afe::Json integ;
        if (b && carried_.count(std::string(b->name))) {
            const auto& old = carried_[std::string(b->name)];
            afe::Json diffs = afe::Json::array();
            auto& drv = ctx_.session->driver(std::string(b->name));
            for (const auto& r : b->registers) {
                if (r.access != afe::regmap::Access::RW) continue;
                auto it = old.find(std::string(r.name));
                if (it == old.end()) continue;
                std::uint32_t now = drv.get(std::string(r.name));
                std::uint32_t was = r.readback(it->second.value);
                if (r.readback(now) != was) diffs.push_back(afe::Json(afe::Json::Array{afe::Json(std::string(r.name)), afe::Json(static_cast<std::int64_t>(was)), afe::Json(static_cast<std::int64_t>(now))}));
            }
            integ = afe::Json::object();
            integ["block"] = std::string(b->name);
            integ["diffs"] = diffs;
        }
        for (const auto& [name, sh] : carried_) {   // C5: shadows of the other blocks survive
            auto& d = ctx_.session->driver(name).shadow();
            for (const auto& [reg, v] : sh)
                if (!d.count(reg)) d[reg] = v;
        }
        if (b) ctx_.session->driver(std::string(b->name)).read();
        {
            std::lock_guard<std::mutex> lk(m_);
            snap_.link = LinkState::Open;
            snap_.block = b ? std::string(b->name) : "";
            snap_.integrity = integ;
            snap_.generation++;
        }
        poll_wall_prev_ = -1;
        last_wall_rate_ = 0;
        ctx_.publish();
    } catch (...) {
        do_close(c.kind == Connection::Kind::Emulator ? LinkState::Closed : LinkState::Lost);
        throw;
    }
}

}  // namespace afeui
