// emulator.hpp - emulated all-in-one board(s) for development without hardware, an exact
// port of proto/afebench/emulator (regfile.py, board.py, models.py, capture.py, truth.py):
// the same arithmetic in the same order and CPython's random generator (pyrandom.hpp), so a
// session against this emulator sends and receives the same bytes as against the Python one.
//
//   afe::emu::AioBoard board(3);                    // SW1:SW0 = 11: CDR on the UART
//   afe::EmulatorTransport t(board);
//   two boards on one cable:
//   AioBoard a(0, {}, "A"), b(0, BoardParams{.seed = 2, .clk_ppm = 40}, "B");
//   auto line = connect(a, b, Cable{});
#pragma once
#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "afe/pyrandom.hpp"
#include "afe/regmap.hpp"
#include "afe/transport.hpp"

namespace afe::emu {

inline constexpr double SETTLE_S = 65536.0 / 60e6;
inline constexpr double CMD_TIMEOUT_S = (1 << 20) / 60e6;
inline constexpr double F_HS = 480e6, F_FS = 12e6, F_LS = 1.5e6;
inline constexpr double TICK = 1.0 / 60e6;
inline constexpr double FS_SWING_MV = 3300.0;

// CPython float floor division and modulo (Objects/floatobject.c float_divmod)
std::pair<double, double> py_divmod(double vx, double wx);
inline double py_floordiv(double a, double b) { return py_divmod(a, b).first; }
inline double py_mod(double a, double b) { return py_divmod(a, b).second; }

struct BoardParams {
    std::uint64_t seed = 1;
    double sq_ratio = 0.095;
    double dc_ratio = 0.470;
    double pll_v480 = 3.20;
    double pll_kvco = 20e6;
    double pll_t_lock = 64e-6;
    double pll_t_dld = 18e-6;
    double pll_replica_gain = 0.975;
    double ext_ref_hz = 26e6;
    double cdr_offset_ppm = 350.0;
    double cdr_kc = 14e6;
    double cdr_kva = -20e6;
    double cdr_open_coarse_v = 3.12;
    double cdr_pull_ppm = 2500.0;
    int cdr_eye_center = 19;
    int cdr_eye_half = 7;
    double rx_jitter_ps = 60.0;
    double rx_ppm = 30.0;
    double rx_skew_ps = 60.0;
    double clk_ppm = 0.0;
    bool host_load = false;
    bool vbus = false;
};

struct Faults {
    int drop_replies = 0;
    std::vector<std::uint8_t> garbage;
    double mute_until = -1.0;
    long dump_drop_at = -1;
    int random_writes = 0;
    bool old_fw = false;   // bitstream without FW-1 (select), FW-3 (timeout), FW-7 (CRC)
};

struct Cable {
    std::string name = "USB-C 1 m";
    double length_m = 1.0;
    double loss_db = 1.0;
    double jitter_ps = 20.0;
    double delay_ns = 5.0;
    double gain() const;
};

class AioBoard;
class RegFile;

// ---------------------------------------------------------------- models
class Model {
public:
    Model(AioBoard& b, std::string n) : board(b), name(std::move(n)) {}
    virtual ~Model() = default;
    void advance(double t1) {
        if (t1 > t) {
            step(t, t1);
            t = t1;
        }
    }
    virtual void step(double, double) {}
    virtual std::uint64_t ro_value(const std::string&, double) { return 0; }
    virtual void on_write(const regmap::Register&, std::uint32_t, std::uint32_t, int, std::uint8_t, double) {}
    virtual void on_wo(const regmap::Register&, std::uint8_t, double) {}
    virtual void on_pulse(const regmap::Field&, double) {}
    virtual std::uint32_t dump_word(std::uint32_t) { return 0; }

    AioBoard& board;
    std::string name;
    double t = 0.0;
    RegFile* regs = nullptr;
};

class TxModel : public Model {
public:
    explicit TxModel(AioBoard& b) : Model(b, "TX") {}
    std::uint32_t speed() const;
    int body_bytes() const;
    double packet_time();
    double cycle_time();
    void update_dac();
    long packets_total(double tt);
    bool drives_line(double tt) const;
    double hs_current_ma() const { return 17.78 * dac_code / 1200.0; }
    void step(double t0, double t1) override;
    std::uint64_t ro_value(const std::string& reg, double tt) override;
    void on_write(const regmap::Register& r, std::uint32_t old, std::uint32_t nw, int k, std::uint8_t b, double tt) override;
    void on_wo(const regmap::Register& r, std::uint8_t b, double tt) override;

    bool running = false;
    double t_start = 0.0;
    bool single = false;
    long pkts_done = 0;
    std::array<std::uint8_t, 64> buf{};
    int dac_code = 1200;
    long hs_bursts = 0;
    long bursts = 0;
    double t_stop = -1.0;

private:
    void stop_at(double tt);
    struct PtKey {
        std::uint32_t sp, pat;
        bool sync;
        std::uint32_t n;
        std::array<std::uint8_t, 64> buf;
        bool operator==(const PtKey&) const = default;
    };
    std::optional<PtKey> pt_key_;
    double pt_ = 0.0;
};

class RxModel : public Model {
public:
    explicit RxModel(AioBoard& b) : Model(b, "RX") {}
    double sq_trip_mv() const;
    double dc_trip_mv() const;
    void step(double t0, double t1) override;
    void on_pulse(const regmap::Field& f, double tt) override;
    std::uint64_t ro_value(const std::string& reg, double tt) override;
    std::uint32_t dump_word(std::uint32_t index) override;

    std::uint32_t sq_cnt = 0, dc_cnt = 0;
    bool armed = false, done = false;
    std::uint32_t trig_addr = 0;
    std::uint64_t capture_id = 0;
    long last_bursts = 0;
    std::uint32_t trig_src = 0;
    AioBoard* talker = nullptr;
    std::vector<std::uint32_t> cap;   // empty: never triggered

private:
    void trigger();
};

class PllModel : public Model {
public:
    explicit PllModel(AioBoard& b) : Model(b, "PLL") {}
    struct State {
        double v, f;
        bool locked;
    };
    double f_ref() const;
    double vco_hz(double v) const;
    std::pair<double, double> target_v() const;
    bool enabled() const;
    State state(double tt) const;
    void step(double t0, double t1) override;
    void program();
    void on_write(const regmap::Register& r, std::uint32_t old, std::uint32_t nw, int k, std::uint8_t b, double tt) override;
    void on_wo(const regmap::Register& r, std::uint8_t b, double tt) override;
    void on_pulse(const regmap::Field& f, double tt) override;
    double cdr_ch_out_v(double tt) const { return state(tt).v * board_p_replica(); }
    std::uint64_t ro_value(const std::string& reg, double tt) override;

    double t_en = 0.0;
    std::optional<double> lock_seen, dld_seen;
    bool lol = false;
    std::array<std::uint32_t, 3> prog{1, 10, 1};
    bool open_prog = false;
    int restarts = 1;
    bool was_locked = false;

private:
    double board_p_replica() const;
};

class CdrModel : public Model {
public:
    explicit CdrModel(AioBoard& b) : Model(b, "CDR") {}
    bool alive() const;
    double coarse_v(double tt) const;
    double free_hz(double tt) const;
    enum class Src { None, Fpga, Rx };
    Src data_source() const;
    double ppm(double tt) const { return (free_hz(tt) / F_HS - 1) * 1e6; }
    double data_ppm(double tt);
    bool locked(double tt);
    int lost_bits(double tt);
    double pkt_time() const;
    double ber() const;
    void step(double t0, double t1) override;
    void on_write(const regmap::Register& r, std::uint32_t old, std::uint32_t nw, int k, std::uint8_t b, double tt) override;
    void on_pulse(const regmap::Field& f, double tt) override;
    std::uint64_t ro_value(const std::string& reg, double tt) override;

    std::uint32_t txpkt = 0, rxpkt = 0, rxok = 0, losts = 0;
    std::uint32_t lostmax = 0, lostmin = 255;
    double pbits = 0.0, perr = 0.0;
    double t_run = 0.0;
    long pk_base = 0;
    long last_line_bursts = 0;

private:
    void rx(long n, bool ok, double tt);
};

// ---------------------------------------------------------------- register file
class RegFile {
public:
    RegFile(const regmap::Block& b, Model* model, double baud = 921600.0);
    const regmap::Block& block;
    Model* model;

    std::uint32_t get(const std::string& reg) const;
    std::uint32_t f(const std::string& reg, const std::string& field) const;
    void set_field(const std::string& reg, const std::string& field, std::uint32_t v);
    void store_set(const std::string& reg, std::uint32_t v);   // raw store (models)
    void event(const std::string& name) { ++events[name]; }

    ByteDevice::Reply rx_byte(std::uint8_t b, double tt);
    bool cmd_idle() const { return cst_ == 0; }
    void cmd_reset() { cst_ = 0; }

    std::map<std::string, long> events;
    double tx_busy_until = 0.0, d_busy_until = 0.0;
    long dropped_replies = 0, ignored_bytes = 0;

private:
    std::size_t index(const std::string& reg) const;
    ByteDevice::Reply reply(const std::vector<std::uint8_t>& data, double t, bool force = false);
    std::uint8_t read(std::uint8_t addr, double tt);
    void write(std::uint8_t addr, std::uint8_t b, double tt);

    double bt_;
    std::uint32_t addr_mask_;
    std::vector<std::uint32_t> store_;   // per register (rw only meaningful)
    int cst_ = 0;
    char cmd_ = 0;
    std::uint8_t addr_ = 0;
    std::vector<std::uint8_t> args_;
    std::uint32_t hold_ = 0;
    std::uint16_t dcrc_ = 0xFFFF;
};

// ---------------------------------------------------------------- line
class Line {
public:
    explicit Line(std::optional<Cable> c = std::nullopt) : cable(std::move(c)) {}
    void attach(AioBoard& b);
    std::vector<AioBoard*> drivers(std::optional<double> t = std::nullopt);
    std::vector<AioBoard*> talkers(double tt);
    bool active(double tt) { return !drivers(tt).empty(); }
    bool hs_active(double tt) { return !talkers(tt).empty(); }
    long hs_bursts(double tt);
    long bursts(double tt);
    void note_start(AioBoard& b, double tt);
    AioBoard* recent_talker(double tt, double window = 0.005);
    double amplitude_mv(AioBoard* at_board = nullptr, AioBoard* talker = nullptr);
    double hs_amplitude_mv(AioBoard* at_board = nullptr);
    std::pair<int, int> fs_levels() const;

    struct Collision {
        double t;
        std::string board;
        std::vector<std::string> others;
    };
    std::vector<AioBoard*> boards;
    std::optional<Cable> cable;
    bool dm_pullup = false;
    std::vector<Collision> collisions;

private:
    void advance_txs(double tt);
};

// put boards a and b on one line through a cable (replaces their own lines)
std::shared_ptr<Line> connect(AioBoard& a, AioBoard& b, Cable cable = Cable{});

// ---------------------------------------------------------------- board
class AioBoard : public ByteDevice {
public:
    static constexpr std::array<const char*, 4> ORDER{"TX", "RX", "PLL", "CDR"};

    explicit AioBoard(int sw = 0, BoardParams params = {}, std::string name = "A", double baud = 921600.0);
    AioBoard(const AioBoard&) = delete;
    AioBoard& operator=(const AioBoard&) = delete;

    std::string name;
    BoardParams p;
    PyRandom rng;
    double baud;
    double bt;
    Faults faults;
    TxModel tx;
    RxModel rx;
    PllModel pll;
    CdrModel cdr;
    RegFile tx_regs, rx_regs, pll_regs, cdr_regs;
    std::shared_ptr<Line> line_owner;   // keeps the line alive
    Line* line = nullptr;
    int sw, sel;
    double t_sw = 0.0, last_rx_end = 0.0, last_tx_end = 0.0, t = 0.0;
    std::vector<std::pair<double, std::function<void()>>> pending;
    long dump_count = 0;
    Clock* clock = nullptr;

    int vbus() const { return p.vbus ? 1 : 0; }
    std::string selected() const { return ORDER[static_cast<std::size_t>(sel)]; }
    RegFile& regs_of(const std::string& block);
    Model& model_of(const std::string& block);
    double now() const { return clock ? clock->now() : t; }
    void set_switches(int sw, std::optional<double> at = std::nullopt);
    void schedule(double tt, std::function<void()> fn);

    // ByteDevice
    Reply rx_byte(std::uint8_t b, double tt) override;
    void advance(double tt) override;
    void attach_clock(Clock& c) override {
        if (!clock) clock = &c;
    }
    std::string device_name() const override { return name; }

private:
    void update_select(double tt);
    void select_byte(std::uint8_t b, bool idle);
    int sw_l_ = 0;        // last settled switch position
    bool ovr_ = false;    // selected over the UART (FW-1)
    int ss_ = 0;          // position in the select sequence
    Reply apply_faults(Reply out, double tt);
    void noise_writes(double tt);
};

// ---------------------------------------------------------------- capture (capture.py)
std::vector<std::uint32_t> build_capture(AioBoard& board, RegFile& rx_regs, std::uint32_t trig_src, std::size_t n_words,
                                         std::uint64_t seed = 0, AioBoard* talker = nullptr, bool talker_given = false);

// ---------------------------------------------------------------- truth (truth.py)
using Truth = std::map<std::string, std::function<double()>>;
Truth default_truth(AioBoard& board);
struct ConfirmHook {
    std::string prefix;
    std::function<void(AioBoard&)> apply;
};
const std::vector<ConfirmHook>& confirm_hooks();

inline long py_int_round(double x) { return static_cast<long>(std::nearbyint(x)); }

}  // namespace afe::emu
