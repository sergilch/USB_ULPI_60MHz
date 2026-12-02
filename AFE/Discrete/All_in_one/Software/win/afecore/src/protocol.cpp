// protocol.cpp - see protocol.hpp (same order of bytes and retries as protocol.py)
#include "afe/protocol.hpp"

#include <algorithm>
#include <cstdio>
#include <limits>
#include <optional>

namespace afe {

namespace {
constexpr double SETTLE_S = regmap::protocol::SELECT_SETTLE_US * 1e-6;
constexpr double CMD_TIMEOUT_S = regmap::protocol::CMD_TIMEOUT_US * 1e-6;
constexpr auto SEL_CMD = static_cast<std::uint8_t>(regmap::protocol::CMD_SELECT);
constexpr auto SEL_MAGIC = static_cast<std::uint8_t>(regmap::protocol::SELECT_MAGIC);

std::string hex2(unsigned v) {
    char b[8];
    std::snprintf(b, sizeof b, "%02Xh", v & 0xFFu);
    return b;
}
std::string hexv(std::uint32_t v) {
    char b[16];
    std::snprintf(b, sizeof b, "%Xh", v);
    return b;
}
}  // namespace

BlockMismatch::BlockMismatch(const regmap::Block& exp, std::uint8_t g)
    : LinkError([&] {
          const regmap::Block* gb = regmap::block_by_id(g);
          return std::string("block ") + std::string(exp.name) + " expected, the UART is on " +
                 (gb ? std::string(gb->name) : "ID " + hex2(g)) + " (SW1:SW0 changed?)";
      }()),
      expected(exp), got(g) {}

std::uint32_t field_code(const regmap::Field& f, const FieldValue& v) {
    if (const auto* s = std::get_if<std::string>(&v)) return regmap::code(f, *s);
    std::int64_t x = std::get<std::int64_t>(v);
    if (x < 0) throw regmap::RegmapError(std::string(f.name) + ": negative value");
    return static_cast<std::uint32_t>(x);
}

std::uint16_t crc16_ccitt(std::uint16_t crc, const std::uint8_t* d, std::size_t n) {
    std::uint32_t c = crc;
    for (std::size_t i = 0; i < n; ++i) {
        c ^= static_cast<std::uint32_t>(d[i]) << 8;
        for (int k = 0; k < 8; ++k) c = ((c & 0x8000u) ? (c << 1) ^ 0x1021u : c << 1) & 0xFFFFu;
    }
    return static_cast<std::uint16_t>(c);
}

Link::Link(Transport& t, double latency_, int retries_, int chunk_)
    : latency(latency_), retries(retries_), chunk(chunk_), t_(t), bt_(10.0 / t.baud()) {}

// ------------------------------------------------------------ low level
void Link::send(const Bytes& data) {
    t_.write(data);
    stats_.bytes_out += static_cast<long>(data.size());
}

Bytes Link::recv(std::size_t n, std::size_t sent) {
    double timeout = static_cast<double>(n + sent) * bt_ * 1.1 + latency;
    Bytes got = t_.read(n, timeout);
    stats_.bytes_in += static_cast<long>(got.size());
    if (got.size() < n) {
        ++stats_.timeouts;
        throw LinkTimeout(std::to_string(got.size()) + " of " + std::to_string(n) + " bytes");
    }
    return got;
}

std::uint8_t Link::resync() {
    std::lock_guard<std::recursive_mutex> lk(m_);
    ++stats_.resyncs;
    std::optional<std::string> last;
    for (int i = 0; i < 3; ++i) {
        t_.flush_input();
        clock().sleep(std::max(SETTLE_S, CMD_TIMEOUT_S) * 1.1);
        t_.flush_input();
        send({READ, 0x00});
        Bytes got;
        try {
            got = recv(1, 2);
        } catch (const LinkTimeout& e) {
            last = e.what();
            continue;
        }
        if (regmap::block_by_id(got[0])) return got[0];
        last = "unknown ID " + hex2(got[0]);
    }
    throw LinkError(last ? *last : "resync failed");
}

// ------------------------------------------------------------ block select (FW-1)
bool Link::select(const regmap::Block& b) {
    const Bytes frame{SEL_CMD, SEL_MAGIC, static_cast<std::uint8_t>(regmap::protocol::SELECT_BASE + b.sw), READ, 0x00};
    std::lock_guard<std::recursive_mutex> lk(m_);
    for (int attempt = 0; attempt < 2; ++attempt) {
        try {
            send(frame);
            return recv(1, frame.size())[0] == b.id;
        } catch (const LinkTimeout&) {
            if (attempt) return false;
        }
        try {
            resync();
        } catch (const LinkError&) {
            return false;
        }
    }
    return false;
}

void Link::select_release() {
    std::lock_guard<std::recursive_mutex> lk(m_);
    send({SEL_CMD, SEL_MAGIC, static_cast<std::uint8_t>(regmap::protocol::SELECT_RELEASE)});
}

// ------------------------------------------------------------ reads
std::uint8_t Link::read_id() {
    std::lock_guard<std::recursive_mutex> lk(m_);
    send({READ, 0x00});
    return recv(1, 2)[0];
}

const regmap::Block& Link::identify() {
    std::lock_guard<std::recursive_mutex> lk(m_);
    std::uint8_t i;
    try {
        i = read_id();
    } catch (const LinkTimeout&) {
        i = resync();
    }
    const regmap::Block* b = regmap::block_by_id(i);
    if (!b) {
        i = resync();
        b = regmap::block_by_id(i);
    }
    if (!b) throw LinkError("unknown ID " + hex2(i));
    return *b;
}

Bytes Link::read_bytes(const regmap::Block& b, const std::vector<std::uint8_t>& addrs, bool guard) {
    for (auto a : addrs)
        if (b.addr_bits < 8 && (a >> b.addr_bits))
            throw std::invalid_argument(std::string(b.name) + " decodes " + std::to_string(b.addr_bits) +
                                        " address bits: " + hex2(a) + " would alias");
    Bytes out;
    std::lock_guard<std::recursive_mutex> lk(m_);
    for (std::size_t i = 0; i < addrs.size(); i += MAX_BATCH) {
        std::size_t k = std::min<std::size_t>(MAX_BATCH, addrs.size() - i);
        Bytes got = batch(b, addrs.data() + i, k, guard);
        out.insert(out.end(), got.begin(), got.end());
    }
    return out;
}

Bytes Link::batch(const regmap::Block& b, const std::uint8_t* addrs, std::size_t n, bool guard) {
    std::vector<std::uint8_t> seq;
    if (guard) seq.push_back(0x00);
    seq.insert(seq.end(), addrs, addrs + n);
    if (guard) seq.push_back(0x00);
    Bytes frame;
    for (auto a : seq) {
        frame.push_back(READ);
        frame.push_back(a);
    }
    for (int attempt = 0; attempt <= retries; ++attempt) {
        try {
            send(frame);
            Bytes got = recv(seq.size(), frame.size());
            ++stats_.batches;
            stats_.reads += static_cast<long>(n);
            if (guard && (got.front() != b.id || got.back() != b.id)) {
                std::uint8_t badb = got.front() != b.id ? got.front() : got.back();
                if (regmap::block_by_id(badb) && got.front() == got.back()) throw BlockMismatch(b, badb);
                throw LinkError("garbled guard " + hex2(got.front()) + " / " + hex2(got.back()));
            }
            if (guard) return Bytes(got.begin() + 1, got.end() - 1);
            return got;
        } catch (const BlockMismatch&) {
            throw;
        } catch (const LinkError&) {
            if (attempt == retries) throw;
            ++stats_.retries;
            std::uint8_t i = resync();
            if (guard && i != b.id) throw BlockMismatch(b, i);
        }
    }
    throw LinkError("unreachable");
}

RegValues Link::read_regs(const regmap::Block& b, const std::vector<std::string>& names, bool guard) {
    std::vector<const regmap::Register*> regs;
    std::vector<std::uint8_t> addrs;
    for (const auto& n : names) {
        const auto& r = regmap::reg(b, n);
        regs.push_back(&r);
        for (int k = 0; k < r.nbytes(); ++k) addrs.push_back(static_cast<std::uint8_t>(r.addr + k));   // latch
    }
    Bytes raw = read_bytes(b, addrs, guard);
    RegValues vals;
    std::size_t i = 0;
    for (const auto* r : regs) {
        std::uint32_t v = 0;
        for (int k = 0; k < r->nbytes(); ++k) v |= static_cast<std::uint32_t>(raw[i + k]) << (8 * k);
        vals[std::string(r->name)] = v;
        i += r->nbytes();
    }
    return vals;
}

std::uint32_t Link::read_reg(const regmap::Block& b, const std::string& name) {
    return read_regs(b, {name})[name];
}
std::uint32_t Link::read_reg(const regmap::Block& b, const regmap::Register& r) {
    return read_reg(b, std::string(r.name));
}

// ------------------------------------------------------------ writes
void Link::write_raw(std::uint8_t addr, std::uint8_t data) {
    std::lock_guard<std::recursive_mutex> lk(m_);
    send({WRITE, addr, data});
    ++stats_.writes;
}

void Link::write_reg(const regmap::Block& b, const regmap::Register& r, std::uint32_t value, bool verify) {
    if (r.access == regmap::Access::RO)
        throw std::invalid_argument(std::string(b.name) + "." + std::string(r.name) + " is read-only");
    if (r.width < 32 && value >= (1u << r.width))
        throw std::invalid_argument(std::string(b.name) + "." + std::string(r.name) + ": " + std::to_string(value) +
                                    " does not fit " + std::to_string(r.width) + " bits");
    Bytes frame;
    for (int k = 0; k < r.nbytes(); ++k) {   // low first: a "high" commit sees the whole value
        frame.push_back(WRITE);
        frame.push_back(static_cast<std::uint8_t>(r.addr + k));
        frame.push_back(static_cast<std::uint8_t>((value >> (8 * k)) & 0xFF));
    }
    std::lock_guard<std::recursive_mutex> lk(m_);
    send(frame);
    stats_.writes += r.nbytes();
    if (verify && r.access == regmap::Access::RW) {
        std::uint32_t got = read_reg(b, r);
        std::uint32_t want = r.readback(value);
        if (got != want)
            throw VerifyError(std::string(b.name) + "." + std::string(r.name) + ": wrote " + hexv(value) + ", read " +
                              hexv(got) + " (expected " + hexv(want) + ")");
    }
}

std::uint32_t Link::write_fields(const regmap::Block& b, const std::string& name, const FieldValues& fields,
                                 bool verify) {
    const auto& r = regmap::reg(b, name);
    std::lock_guard<std::recursive_mutex> lk(m_);
    std::uint32_t cur = r.access == regmap::Access::RW ? regmap::rmw_base(r, read_reg(b, r)) : 0;
    std::uint32_t v = cur;
    for (const auto& [fname, fv] : fields) {
        const auto& f = regmap::field(r, fname);
        if (f.access == regmap::Access::Pulse)
            throw std::invalid_argument(fname + " is a pulse field: use pulse()");
        v = regmap::put_checked(f, v, field_code(f, fv));
    }
    write_reg(b, r, v, verify);
    return v;
}

void Link::pulse(const regmap::Block& b, const std::string& name, const std::string& fname) {
    const auto& r = regmap::reg(b, name);
    const auto& f = regmap::field(r, fname);
    if (f.access != regmap::Access::Pulse) throw std::invalid_argument(name + "." + fname + " is not a pulse field");
    std::lock_guard<std::recursive_mutex> lk(m_);
    std::uint32_t cur = regmap::rmw_base(r, read_reg(b, r));
    write_reg(b, r, cur | f.mask());
}

// ------------------------------------------------------------ dump
std::vector<std::uint32_t> Link::dump(std::uint32_t off, std::uint32_t n, bool verify, int chunk_,
                                      const regmap::Block* block) {
    const regmap::Block& b = block ? *block : regmap::block("RX");
    std::uint32_t c = static_cast<std::uint32_t>(chunk_ > 0 ? chunk_ : chunk);
    std::vector<std::uint32_t> words;
    std::lock_guard<std::recursive_mutex> lk(m_);
    if (read_id() != b.id) {
        std::uint8_t i = resync();
        if (i != b.id) throw BlockMismatch(b, i);
    }
    ++stats_.dumps;
    const bool crc = verify && (read_reg(b, "FEAT") & 1u);
    std::uint32_t pos = 0;
    while (pos < n) {
        std::uint32_t k = std::min(c, n - pos);
        auto ws = dump_chunk(b, off + pos, k, verify, crc);
        words.insert(words.end(), ws.begin(), ws.end());
        pos += k;
    }
    return words;
}

std::vector<std::uint32_t> Link::dump_chunk(const regmap::Block& b, std::uint32_t off, std::uint32_t n, bool verify,
                                            bool crc) {
    Bytes frame{DUMP, static_cast<std::uint8_t>(off & 0xFF), static_cast<std::uint8_t>((off >> 8) & 0xFF),
                static_cast<std::uint8_t>(n & 0xFF), static_cast<std::uint8_t>((n >> 8) & 0xFF)};
    std::optional<std::vector<std::uint32_t>> prev;
    for (int attempt = 0; attempt < 2 * retries + 3; ++attempt) {
        send(frame);
        Bytes raw;
        try {
            raw = recv(4 * static_cast<std::size_t>(n), frame.size());
        } catch (const LinkTimeout&) {
            ++stats_.dump_rereads;
            t_.flush_input();
            clock().sleep(2e-3);
            prev.reset();
            continue;
        }
        std::vector<std::uint32_t> ws(n);
        for (std::uint32_t i = 0; i < n; ++i)
            ws[i] = raw[4 * i] | raw[4 * i + 1] << 8 | raw[4 * i + 2] << 16 | static_cast<std::uint32_t>(raw[4 * i + 3]) << 24;
        if (!verify) return ws;
        if (crc) {   // one pass: the FPGA's CRC of arguments + data
            std::uint16_t c = crc16_ccitt(0xFFFF, frame.data() + 1, frame.size() - 1);
            c = crc16_ccitt(c, raw.data(), raw.size());
            if (read_reg(b, "DUMP_CRC") == c) return ws;
            ++stats_.dump_rereads;
            continue;
        }
        if (prev && *prev == ws) return ws;
        if (prev) ++stats_.dump_rereads;
        prev = std::move(ws);
    }
    throw LinkError("dump of " + std::to_string(n) + " words at " + std::to_string(off) + " failed");
}

// ------------------------------------------------------------ link check (C7)
LinkCheck Link::link_check(int n) {
    const auto& blk = identify();
    double t0 = clock().now();
    read_id();
    double rtt1 = clock().now() - t0;
    t0 = clock().now();
    read_bytes(blk, std::vector<std::uint8_t>(64, 0), false);
    double rtt64 = clock().now() - t0;
    int errors = 0, done = 0;
    while (done < n) {
        int k = std::min(MAX_BATCH, n - done);
        try {
            Bytes got = read_bytes(blk, std::vector<std::uint8_t>(static_cast<std::size_t>(k), 0), false);
            for (auto x : got)
                if (x != blk.id) ++errors;
        } catch (const LinkError&) {
            errors += k;
        }
        done += k;
    }
    return LinkCheck{std::string(blk.name), rtt1 * 1e3, rtt64 * 1e3, n, errors,
                     rtt64 > 0 ? 64.0 / rtt64 : std::numeric_limits<double>::infinity()};
}

}  // namespace afe
