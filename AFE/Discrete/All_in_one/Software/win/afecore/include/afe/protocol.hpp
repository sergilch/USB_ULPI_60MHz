// protocol.hpp - the W / R / D protocol of the block controllers (SOFTWARE_PLAN.md 4.2),
// port of proto/afebench/protocol.py:
//
//   Link link(transport);
//   const auto& blk = link.identify();                       // block of the selected switches
//   auto vals = link.read_regs(blk, {"STATUS", "FCNT"});     // one guarded batch
//   link.write_reg(blk, "DACA", 2650, true);                 // verified
//   link.pulse(blk, "CTRL", "CLR");
//   auto words = link.dump(0, 8192, true);                   // RX capture buffer
//
//  1. batching: n reads go out as one write of 2n bytes, the reply is n bytes
//  2. block-ID guard: every batch starts and ends with R 00
//  3. multi-byte registers: low byte first, consecutively (the latch)
//  4. writes: whole frames; optional read-back; pulse bits never written back in an RMW
//  5. dump: exclusive, chunked, short chunks re-read, optional verified mode
//     (DUMP_CRC of the FPGA; older bitstreams: every chunk read twice)
//  6. resync after an error: purge, wait > 17.5 ms (cut frame dropped), read ID (3 tries)
//  7. select(block): block select over the UART (FW-1); false on an old bitstream
// Reads are retried after a resync; writes are not.
#pragma once
#include <cstdint>
#include <map>
#include <mutex>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "afe/regmap.hpp"
#include "afe/transport.hpp"

namespace afe {

class LinkError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};
class LinkTimeout : public LinkError {
public:
    using LinkError::LinkError;
};
class BlockMismatch : public LinkError {
public:
    BlockMismatch(const regmap::Block& expected, std::uint8_t got);
    const regmap::Block& expected;
    std::uint8_t got;
};
class VerifyError : public LinkError {
public:
    using LinkError::LinkError;
};

// a field value: number or enum name
using FieldValue = std::variant<std::int64_t, std::string>;
using FieldValues = std::vector<std::pair<std::string, FieldValue>>;   // in the caller's order
using RegValues = std::map<std::string, std::uint32_t>;

struct LinkStats {
    long batches = 0, reads = 0, writes = 0, bytes_out = 0, bytes_in = 0, timeouts = 0, resyncs = 0,
         retries = 0, dumps = 0, dump_rereads = 0;
};

struct LinkCheck {
    std::string block;
    double rtt_one_ms, rtt_batch64_ms;
    int reads, errors;
    double reads_per_s;
};

// CRC-16 of the dump (DUMP_CRC): polynomial 1021h, MSB first; start with crc = FFFFh
std::uint16_t crc16_ccitt(std::uint16_t crc, const std::uint8_t* d, std::size_t n);

class Link {
public:
    static constexpr int MAX_BATCH = 256;   // reads per batch (512 bytes out)
    static constexpr std::uint8_t READ = 0x52, WRITE = 0x57, DUMP = 0x44;

    explicit Link(Transport& t, double latency = 0.05, int retries = 2, int chunk = 1024);

    Transport& transport() { return t_; }
    Clock& clock() { return t_.clock(); }
    const LinkStats& stats() const { return stats_; }
    std::recursive_mutex& mutex() { return m_; }

    // reads
    std::uint8_t resync();
    bool select(const regmap::Block& b);
    void select_release();
    std::uint8_t read_id();
    const regmap::Block& identify();
    Bytes read_bytes(const regmap::Block& b, const std::vector<std::uint8_t>& addrs, bool guard = true);
    RegValues read_regs(const regmap::Block& b, const std::vector<std::string>& names, bool guard = true);
    std::uint32_t read_reg(const regmap::Block& b, const std::string& name);
    std::uint32_t read_reg(const regmap::Block& b, const regmap::Register& r);

    // writes
    void write_raw(std::uint8_t addr, std::uint8_t data);
    void write_reg(const regmap::Block& b, const regmap::Register& r, std::uint32_t value, bool verify = false);
    void write_reg(const regmap::Block& b, const std::string& name, std::uint32_t value, bool verify = false) {
        write_reg(b, regmap::reg(b, name), value, verify);
    }
    std::uint32_t write_fields(const regmap::Block& b, const std::string& name, const FieldValues& fields,
                               bool verify = false);
    void pulse(const regmap::Block& b, const std::string& name, const std::string& field);

    // dump (RX)
    std::vector<std::uint32_t> dump(std::uint32_t off, std::uint32_t n, bool verify = false, int chunk = 0,
                                    const regmap::Block* block = nullptr);

    // link check (C7)
    LinkCheck link_check(int n = 1000);

    double latency;
    int retries;
    int chunk;

private:
    void send(const Bytes& data);
    Bytes recv(std::size_t n, std::size_t sent = 0);
    Bytes batch(const regmap::Block& b, const std::uint8_t* addrs, std::size_t n, bool guard);
    std::vector<std::uint32_t> dump_chunk(const regmap::Block& b, std::uint32_t off, std::uint32_t n, bool verify,
                                          bool crc);

    Transport& t_;
    double bt_;
    LinkStats stats_;
    std::recursive_mutex m_;
};

// value of a field from a FieldValue (enum names through the regmap)
std::uint32_t field_code(const regmap::Field& f, const FieldValue& v);

}  // namespace afe
