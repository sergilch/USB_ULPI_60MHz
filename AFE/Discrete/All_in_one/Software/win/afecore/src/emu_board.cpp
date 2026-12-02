// emu_board.cpp - RegFile (regfile.py), Line / connect / AioBoard (board.py)
#include <algorithm>
#include <cmath>
#include <stdexcept>

#include "afe/emulator.hpp"
#include "afe/protocol.hpp"

namespace afe::emu {

std::pair<double, double> py_divmod(double vx, double wx) {
    if (wx == 0.0) throw std::domain_error("float divmod()");
    double mod = std::fmod(vx, wx);
    double div = (vx - mod) / wx;
    if (mod != 0.0) {
        if ((wx < 0) != (mod < 0)) {
            mod += wx;
            div -= 1.0;
        }
    } else {
        mod = std::copysign(0.0, wx);
    }
    double floordiv;
    if (div != 0.0) {
        floordiv = std::floor(div);
        if (div - floordiv > 0.5) floordiv += 1.0;
    } else {
        floordiv = std::copysign(0.0, vx / wx);
    }
    return {floordiv, mod};
}

double Cable::gain() const { return std::pow(10.0, -loss_db / 20.0); }

// ====================================================================== RegFile
RegFile::RegFile(const regmap::Block& b, Model* m, double baud)
    : block(b), model(m), bt_(10.0 / baud), addr_mask_((1u << b.addr_bits) - 1u), store_(b.registers.size(), 0) {
    for (std::size_t i = 0; i < b.registers.size(); ++i)
        if (b.registers[i].access == regmap::Access::RW) store_[i] = b.registers[i].reset;
}

std::size_t RegFile::index(const std::string& reg) const {
    for (std::size_t i = 0; i < block.registers.size(); ++i)
        if (block.registers[i].name == reg) return i;
    throw std::out_of_range(std::string(block.name) + " has no register " + reg);
}

std::uint32_t RegFile::get(const std::string& reg) const { return store_[index(reg)]; }

std::uint32_t RegFile::f(const std::string& reg, const std::string& field) const {
    std::size_t i = index(reg);
    return regmap::field(block.registers[i], field).get(store_[i]);
}

void RegFile::set_field(const std::string& reg, const std::string& field, std::uint32_t v) {
    std::size_t i = index(reg);
    const auto& r = block.registers[i];
    store_[i] = r.readback(regmap::put_checked(regmap::field(r, field), store_[i], v));
}

void RegFile::store_set(const std::string& reg, std::uint32_t v) { store_[index(reg)] = v; }

ByteDevice::Reply RegFile::rx_byte(std::uint8_t b, double t) {
    if (t < d_busy_until) {
        ++ignored_bytes;
        return {};
    }
    if (cst_ == 0) {
        char c = 0;
        if (b == 0x57) c = 'W';
        else if (b == 0x52) c = 'R';
        else if (b == 0x44 && regmap::has_capture(block)) c = 'D';
        if (c) {
            cmd_ = c;
            cst_ = 1;
            args_.clear();
        }
        return {};
    }
    if (cmd_ == 'W') {
        if (cst_ == 1) {
            addr_ = b;
            cst_ = 2;
            return {};
        }
        cst_ = 0;
        write(addr_, b, t);
        return {};
    }
    if (cmd_ == 'R') {
        cst_ = 0;
        std::uint8_t v = read(b, t);
        return reply({v}, t);
    }
    args_.push_back(b);   // dump: off_l off_h n_l n_h
    if (args_.size() < 4) return {};
    cst_ = 0;
    std::uint32_t off = args_[0] | static_cast<std::uint32_t>(args_[1]) << 8;
    std::uint32_t n = args_[2] | static_cast<std::uint32_t>(args_[3]) << 8;
    std::vector<std::uint8_t> out;
    out.reserve(4 * static_cast<std::size_t>(n));
    for (std::uint32_t i = 0; i < n; ++i) {
        std::uint32_t w = model ? model->dump_word(off + i) : 0;
        for (int k = 0; k < 4; ++k) out.push_back(static_cast<std::uint8_t>((w >> (8 * k)) & 0xFF));
    }
    dcrc_ = crc16_ccitt(crc16_ccitt(0xFFFF, args_.data(), args_.size()), out.data(), out.size());
    auto items = reply(out, t, true);
    if (!items.empty()) d_busy_until = items.back().first;
    return items;
}

ByteDevice::Reply RegFile::reply(const std::vector<std::uint8_t>& data, double t, bool force) {
    if (!force && t < tx_busy_until) {
        dropped_replies += static_cast<long>(data.size());
        return {};
    }
    double start = std::max(t, tx_busy_until);
    ByteDevice::Reply items;
    items.reserve(data.size());
    for (std::size_t i = 0; i < data.size(); ++i) items.emplace_back(start + static_cast<double>(i + 1) * bt_, data[i]);
    if (!items.empty()) tx_busy_until = items.back().first;
    return items;
}

std::uint8_t RegFile::read(std::uint8_t addr, double t) {
    auto [r, k] = regmap::at(block, addr & addr_mask_);
    if (!r || r->access == regmap::Access::WO) return 0;
    std::size_t i = static_cast<std::size_t>(r - block.registers.data());
    if (r->access == regmap::Access::RW) return static_cast<std::uint8_t>((store_[i] >> (8 * k)) & 0xFF);
    if ((r->name == "DUMP_CRC" || r->name == "FEAT") && model && model->board.faults.old_fw) return 0;
    if (r->name == "DUMP_CRC") return static_cast<std::uint8_t>((dcrc_ >> (8 * k)) & 0xFF);
    if (r->has_const) return static_cast<std::uint8_t>((r->konst >> (8 * k)) & 0xFF);
    if (r->latched) {
        if (k == 0) {
            if (model) model->advance(t);
            std::uint64_t v = model ? model->ro_value(std::string(r->name), t) : 0;
            hold_ = static_cast<std::uint32_t>(v & regmap::mask_bits(r->width));
            return static_cast<std::uint8_t>(hold_ & 0xFF);
        }
        return static_cast<std::uint8_t>((hold_ >> (8 * k)) & 0xFF);
    }
    if (model) model->advance(t);
    return model ? static_cast<std::uint8_t>((model->ro_value(std::string(r->name), t) >> (8 * k)) & 0xFF) : std::uint8_t{0};
}

void RegFile::write(std::uint8_t addr, std::uint8_t b, double t) {
    auto [r, k] = regmap::at(block, addr & addr_mask_);
    if (!r || r->access == regmap::Access::RO) return;
    if (model) model->advance(t);
    if (r->access == regmap::Access::WO) {
        for (const char* name : r->triggers) event(name);
        if (model) model->on_wo(*r, b, t);
        return;
    }
    std::size_t i = static_cast<std::size_t>(r - block.registers.data());
    std::uint32_t old = store_[i];
    std::uint32_t raw = (old & ~(0xFFu << (8 * k))) | (static_cast<std::uint32_t>(b) << (8 * k));
    std::uint32_t nw = r->readback(raw);
    store_[i] = nw;
    if (!r->triggers.empty() && (r->commit != regmap::Commit::HighByte || k == r->nbytes() - 1))
        for (const char* name : r->triggers) event(name);
    if (model) model->on_write(*r, old, nw, k, b, t);
    for (const auto& f : r->fields) {
        if (f.access == regmap::Access::Pulse && (raw & f.mask())) {
            if (f.action) event(f.action);
            if (model) model->on_pulse(f, t);
        }
    }
}

// ====================================================================== Line
void Line::attach(AioBoard& b) {
    boards.push_back(&b);
    b.line = this;
}

void Line::advance_txs(double t) {
    for (auto* b : boards) b->tx.advance(t);
}

std::vector<AioBoard*> Line::drivers(std::optional<double> t) {
    std::vector<AioBoard*> out;
    if (t) {
        advance_txs(*t);   // all advanced first, as _txs() builds its list before filtering
        for (auto* b : boards)
            if (b->tx.drives_line(b->tx.t)) out.push_back(b);
    } else {
        for (auto* b : boards)
            if (b->tx.drives_line(b->tx.t)) out.push_back(b);
    }
    return out;
}

std::vector<AioBoard*> Line::talkers(double t) {
    advance_txs(t);
    std::vector<AioBoard*> out;
    for (auto* b : boards)
        if (b->tx.drives_line(t) && b->tx.speed() == 0) out.push_back(b);
    return out;
}

long Line::hs_bursts(double t) {
    advance_txs(t);
    long s = 0;
    for (auto* b : boards) s += b->tx.hs_bursts;
    return s;
}

long Line::bursts(double t) {
    advance_txs(t);
    long s = 0;
    for (auto* b : boards) s += b->tx.bursts;
    return s;
}

void Line::note_start(AioBoard& board, double t) {
    std::vector<std::string> others;
    for (auto* b : drivers(t))
        if (b != &board) others.push_back(b->name);
    if (!others.empty()) collisions.push_back(Collision{t, board.name, others});
}

AioBoard* Line::recent_talker(double t, double window) {
    auto drv = drivers(t);
    if (!drv.empty()) return drv[0];
    for (auto* b : boards)
        if (b->tx.t_stop >= t - window && !b->tx_regs.f("CTRL", "DRV_DIS")) return b;
    return nullptr;
}

double Line::amplitude_mv(AioBoard* at_board, AioBoard* talker) {
    if (!talker) {
        auto drv = drivers();
        if (drv.empty()) return 0.0;
        talker = drv[0];
    }
    TxModel& tx = talker->tx;
    double v;
    if (tx.speed() != 0) {
        v = FS_SWING_MV;
    } else {
        std::vector<double> loads;
        for (auto* b : boards) {
            if (b->tx_regs.f("TERM", "HS_TERM_EN")) loads.push_back(45.0);
            if (b->p.host_load) loads.push_back(45.0);
        }
        double cur = tx.hs_current_ma();
        if (loads.empty()) {
            v = 1000.0;   // unterminated: near the rail
        } else {
            double s = 0;   // sum() starts at int 0
            for (double x : loads) s += 1.0 / x;
            v = cur / s;
        }
    }
    if (at_board && talker != at_board && cable) v *= cable->gain();
    return v;
}

double Line::hs_amplitude_mv(AioBoard* at_board) {
    auto drv = drivers();
    if (drv.empty() || drv[0]->tx.speed() != 0) return 0.0;
    return amplitude_mv(at_board);
}

std::pair<int, int> Line::fs_levels() const {
    bool dp = false;
    for (auto* b : boards)
        if (b->tx_regs.f("TERM", "DP_PULLUP_EN")) dp = true;
    return {dp ? 1 : 0, dm_pullup ? 1 : 0};
}

std::shared_ptr<Line> connect(AioBoard& a, AioBoard& b, Cable cable) {
    auto line = std::make_shared<Line>(std::move(cable));
    for (AioBoard* x : {&a, &b}) {
        line->attach(*x);
        x->line_owner = line;
    }
    return line;
}

// ====================================================================== AioBoard
AioBoard::AioBoard(int sw_, BoardParams params, std::string name_, double baud_)
    : name(std::move(name_)), p(params), rng(params.seed), baud(baud_), bt(10.0 / baud_), tx(*this), rx(*this),
      pll(*this), cdr(*this), tx_regs(regmap::block("TX"), &tx, baud_), rx_regs(regmap::block("RX"), &rx, baud_),
      pll_regs(regmap::block("PLL"), &pll, baud_), cdr_regs(regmap::block("CDR"), &cdr, baud_), sw(sw_), sel(sw_) {
    sw_l_ = sw;
    tx.regs = &tx_regs;
    rx.regs = &rx_regs;
    pll.regs = &pll_regs;
    cdr.regs = &cdr_regs;
    tx.update_dac();
    line_owner = std::make_shared<Line>();
    line_owner->attach(*this);
}

RegFile& AioBoard::regs_of(const std::string& block) {
    if (block == "TX") return tx_regs;
    if (block == "RX") return rx_regs;
    if (block == "PLL") return pll_regs;
    if (block == "CDR") return cdr_regs;
    throw std::invalid_argument("block " + block);
}

Model& AioBoard::model_of(const std::string& block) {
    if (block == "TX") return tx;
    if (block == "RX") return rx;
    if (block == "PLL") return pll;
    if (block == "CDR") return cdr;
    throw std::invalid_argument("block " + block);
}

void AioBoard::set_switches(int s, std::optional<double> at) {
    sw = s & 3;
    t_sw = at ? *at : now();
}

void AioBoard::schedule(double tp, std::function<void()> fn) {
    pending.emplace_back(tp, std::move(fn));
    std::stable_sort(pending.begin(), pending.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
}

void AioBoard::update_select(double tt) {
    if (sel != sw || sw_l_ != sw) {
        double quiet_from = std::max({t_sw, last_rx_end, last_tx_end});
        if (tt - quiet_from >= SETTLE_S) {
            if (!ovr_ || sw != sw_l_) {
                sel = sw;
                ovr_ = false;
            }
            sw_l_ = sw;
        }
    }
}

void AioBoard::advance(double tt) {
    while (!pending.empty() && pending.front().first <= tt) {
        auto [tp, fn] = pending.front();
        pending.erase(pending.begin());
        update_select(tp);
        fn();
    }
    update_select(tt);
    tx.advance(tt);
    rx.advance(tt);
    pll.advance(tt);
    cdr.advance(tt);
    t = std::max(t, tt);
}

// aio_uart_sel: 53h A5h 30h+k / 2Dh, each byte started at a frame boundary
void AioBoard::select_byte(std::uint8_t b, bool idle) {
    const bool last = idle && ss_ == 2;
    ss_ = !idle ? 0 : b == 0x53 ? 1 : (ss_ == 1 && b == 0xA5) ? 2 : 0;
    if (last && b >= 0x30 && b <= 0x33) {
        sel = b & 3;
        ovr_ = true;
    } else if (last && b == 0x2D) {
        ovr_ = false;
    }
}

ByteDevice::Reply AioBoard::rx_byte(std::uint8_t b, double tt) {
    double t_start = tt - bt;
    if (!faults.old_fw && t_start - last_rx_end > CMD_TIMEOUT_S) {   // command timeout (FW-3)
        ss_ = 0;
        for (RegFile* r : {&tx_regs, &rx_regs, &pll_regs, &cdr_regs}) r->cmd_reset();
    }
    while (!pending.empty() && pending.front().first <= t_start) {
        auto [tp, fn] = pending.front();
        pending.erase(pending.begin());
        update_select(tp);
        fn();
    }
    update_select(t_start);
    last_rx_end = tt;
    t = std::max(t, tt);
    if (faults.random_writes) noise_writes(tt);
    RegFile& blk = regs_of(selected());
    bool was_dump_busy = tt < blk.d_busy_until;
    const bool idle = blk.cmd_idle() && t_start >= blk.d_busy_until;
    Reply out = blk.rx_byte(b, tt);
    if (!faults.old_fw) select_byte(b, idle);
    if (!out.empty() && !was_dump_busy && out.size() > 1) {
        ++dump_count;
        if (faults.dump_drop_at >= 0) {
            auto i = static_cast<std::size_t>(faults.dump_drop_at);
            if (i < out.size()) out.erase(out.begin() + static_cast<std::ptrdiff_t>(i));
            faults.dump_drop_at = -1;
        }
    }
    out = apply_faults(std::move(out), tt);
    if (!out.empty()) last_tx_end = std::max(last_tx_end, out.back().first);
    return out;
}

ByteDevice::Reply AioBoard::apply_faults(Reply out, double tt) {
    Faults& f = faults;
    if (out.empty()) return out;
    if (tt < f.mute_until) return {};
    if (f.drop_replies) {
        auto k = std::min<std::size_t>(static_cast<std::size_t>(f.drop_replies), out.size());
        f.drop_replies -= static_cast<int>(k);
        out.erase(out.begin(), out.begin() + static_cast<std::ptrdiff_t>(k));
    }
    if (!f.garbage.empty()) {
        double t0 = !out.empty() ? out.front().first : tt;
        Reply g;
        std::size_t n = f.garbage.size();
        for (std::size_t i = 0; i < n; ++i) g.emplace_back(t0 - static_cast<double>(n - i) * bt, f.garbage[i]);
        f.garbage.clear();
        g.insert(g.end(), out.begin(), out.end());
        out = std::move(g);
    }
    return out;
}

void AioBoard::noise_writes(double tt) {
    RegFile& blk = regs_of(selected());
    while (faults.random_writes) {
        --faults.random_writes;
        std::vector<const regmap::Register*> rws;
        for (const auto& r : blk.block.registers)
            if (r.access == regmap::Access::RW) rws.push_back(&r);
        const regmap::Register* r = rng.choice(rws);
        for (std::uint8_t byte : {std::uint8_t{0x57}, r->addr, static_cast<std::uint8_t>(rng.randrange(256))})
            blk.rx_byte(byte, tt);
    }
}

}  // namespace afe::emu
