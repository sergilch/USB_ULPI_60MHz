// blocks.hpp - typed drivers of the four blocks (SOFTWARE_PLAN.md 4.3), port of
// proto/afebench/blocks.py.  Every driver keeps a shadow of what it last read or
// wrote (value, time), so the UI can show a deselected block (C5).
//   TX  DAC code = 1200 + (TX_AMP - 8) x 30, 0.5 mV / LSB
//   PLL f_bit = 8 x FCNT x f_ref / 2^14, VTUNE = code x 5.02 / 4096
//   CDR f = 8 x FCNT x 60 MHz / 2^20
#pragma once
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "afe/json.hpp"
#include "afe/protocol.hpp"

namespace afe {

inline constexpr double ADC_V = 5.02 / 4096;
inline constexpr double F_SYS = regmap::protocol::CLK_HZ;

// RxDriver::capture: no trigger within the timeout (the prototype's TimeoutError)
class TriggerTimeout : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// one register's settings for BlockDriver::set: a whole value, or fields by RMW
struct RegSetting {
    std::string reg;
    std::optional<std::uint32_t> value;
    FieldValues fields;
    RegSetting(std::string r, std::uint32_t v) : reg(std::move(r)), value(v) {}
    RegSetting(std::string r, FieldValues f) : reg(std::move(r)), fields(std::move(f)) {}
};

struct Shadow {
    std::uint32_t value;
    double t;
};

class BlockDriver {
public:
    BlockDriver(Link& link, std::string_view name, Json calib = Json::object());
    virtual ~BlockDriver() = default;

    Link& link() { return link_; }
    Clock& clock() { return link_.clock(); }
    const regmap::Block& rb() const { return rb_; }
    std::map<std::string, Shadow>& shadow() { return shadow_; }
    Json& calib() { return calib_; }

    bool is_selected();
    RegValues read(const std::vector<std::string>& names = {});   // empty: every readable register
    std::uint32_t get(const std::string& name);
    std::uint32_t field(const std::string& reg, const std::string& fname, bool fresh = true);
    void write(const std::string& name, std::uint32_t value, bool verify = false);
    void set(const std::vector<RegSetting>& regs, bool verify = false);
    void set(const std::string& reg, FieldValues fields, bool verify = false) { set({RegSetting(reg, std::move(fields))}, verify); }
    void pulse(const std::string& reg, const std::string& fname);
    // field -> label (enum name) or number as Json
    Json decode(const std::string& name, std::optional<std::uint32_t> value = std::nullopt);
    Json status() { return decode("STATUS"); }
    virtual Json summary() { return status(); }

protected:
    Link& link_;
    const regmap::Block& rb_;
    std::map<std::string, Shadow> shadow_;
    Json calib_;
};

// ====================================================================== TX
class TxDriver : public BlockDriver {
public:
    explicit TxDriver(Link& l, Json calib = Json::object()) : BlockDriver(l, "TX", std::move(calib)) {}
    static int speed_code(const std::string& speed);   // HS FS LS FS_RATE
    static int amp_code(int tx_amp) { return 1200 + (tx_amp - 8) * 30; }
    // two boards: Bench interlock (SR14), called before the TX drives the line
    std::function<void(TxDriver&)> before_start;
    // user buffer (write-only register): kept here, the shadow of BUF_DATA
    Bytes user_buffer;

    void start(const std::string& pattern = "TEST_PACKET", const std::string& speed = "HS", bool rpt = true,
               std::optional<std::uint32_t> length = std::nullopt, std::optional<std::uint32_t> gap = std::nullopt);
    static const std::vector<std::string>& presets();
    void preset(const std::string& name);
    void stop();
    void idle();
    void load_buffer(const Bytes& data);
    void set_amp(int tx_amp) { write("TRIM_TX", static_cast<std::uint32_t>(tx_amp), true); }
    void dac_override(std::optional<int> code);
    std::string line_state();
    Json summary() override;
};

// ====================================================================== RX
struct CaptureMeta {
    std::string trig;
    int pre = 0, aw = 0, trig_addr = 0, tap_m = 0, tap_s = 0;
    Json to_json() const;
};

class RxDriver : public BlockDriver {
public:
    explicit RxDriver(Link& l, Json calib = Json::object()) : BlockDriver(l, "RX", std::move(calib)) {}
    static constexpr double SQ_RATIO = 0.093, DC_RATIO = 0.475;
    std::pair<double, double> trips_mv();
    void set_thresholds(std::optional<int> v_sq, std::optional<int> v_disc);
    std::pair<std::uint32_t, std::uint32_t> counters();
    static std::uint32_t delta16(std::uint32_t n, std::uint32_t o) { return (n - o) & 0xFFFF; }
    void arm(const std::string& trig = "SQUELCH_FALL", int pre = 64);
    bool wait_done(double timeout = 10.0, double poll = 0.01);
    std::pair<std::vector<std::uint32_t>, CaptureMeta> capture(const std::string& trig = "SQUELCH_FALL", int pre = 64,
                                                               double timeout = 10.0, bool verify = true);
    Json summary() override;
};

// ====================================================================== PLL
class PllDriver : public BlockDriver {
public:
    explicit PllDriver(Link& l, Json calib = Json::object()) : BlockDriver(l, "PLL", std::move(calib)) {}
    double f_ref(double ext_hz = 26e6);
    double f_bit(double ext_hz = 26e6, bool wait = false);
    double vtune_v() { return get("ADC") * ADC_V; }
    void enable(bool on = true);
    void set_refsel(const std::string& refsel, bool real26 = false);
    void set_open_loop(bool on, std::optional<int> dac_mv = std::nullopt);
    void lol_clear() { pulse("CTRL", "LOL_CLR"); }
    std::pair<std::uint32_t, std::uint32_t> lock_cycle(double off_s = 100e-6, double settle_s = 0.01);
    Json summary() override { return summary_ext(26e6); }
    Json summary_ext(double ext_hz);
};

// ====================================================================== CDR
struct Ber {
    double bits, errors;
    std::optional<double> ber, upper95;
};

class CdrDriver : public BlockDriver {
public:
    explicit CdrDriver(Link& l, Json calib = Json::object()) : BlockDriver(l, "CDR", std::move(calib)) {}
    double gate_s() const { return regmap::cdr::T_FCNT_GATE_CLK60_CYCLES / F_SYS; }
    double freq_hz(bool wait = true);
    double ppm(bool wait = true) { return (freq_hz(wait) / 480e6 - 1) * 1e6; }
    void enable(bool on = true);
    void set_data_source(const std::string& src);    // sma | fpga | rx
    void set_coarse_source(const std::string& src);  // open | ext | pll | dac | enum name
    void set_va(int mv);
    void set_coarse(int mv);
    void set_idly(int tap) { write("IDLY", static_cast<std::uint32_t>(tap), true); }
    void set_txmode(const std::string& mode, std::optional<int> txlen = std::nullopt, std::optional<int> txgap = std::nullopt);
    void clear() { pulse("CTRL", "CLR"); }
    std::map<std::string, std::uint32_t> counters(bool wait = true);   // lower-case keys
    static Ber ber(double pbits, double perr);
    Json summary() override;
};

std::unique_ptr<BlockDriver> make_driver(const std::string& name, Link& link, Json calib = Json::object());
std::unique_ptr<BlockDriver> driver_for(Link& link, Json calib = Json::object());
// guided block switch (C4): ask for SW1:SW0 and wait until the ID matches
std::unique_ptr<BlockDriver> wait_for_block(Link& link, const std::string& name,
                                            const std::function<void(const std::string&)>& prompt = nullptr,
                                            double timeout = 120.0, double poll = 0.1);

// Python-compatible rounding (round half to even), used wherever the prototype rounds
double py_round(double x, int ndigits = 0);

}  // namespace afe
