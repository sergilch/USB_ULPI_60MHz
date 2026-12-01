// usb.hpp - USB 2.0 packet helpers (T2 packet editor, X7 expected packets, emulator),
// port of proto/afebench/usb.py: byte streams as tx_seq.v / cdr_txgen.v build them,
// NRZI (J = 1, a 0 toggles), stuffing after six 1s, HS SYNC 32 / FS-LS 8 bits.
#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace afe::usb {

using Bytes = std::vector<std::uint8_t>;

std::uint8_t pid(const std::string& name);              // throws on an unknown name
std::string pid_name(std::uint8_t pid);                  // "?" when unknown; 3Ch = "PRE/ERR"
const Bytes& test_packet();

std::uint16_t crc16(const Bytes& data, std::size_t from = 0, std::size_t to = SIZE_MAX);
std::uint8_t crc5(std::uint32_t value11);
bool crc5_ok(std::uint8_t b1, std::uint8_t b2);

Bytes token(const std::string& pid, int addr = 0, int endp = 0);
Bytes sof(int frame);
Bytes data(const std::string& pid, const Bytes& payload);
Bytes handshake(const std::string& pid);
std::optional<Bytes> templ(const std::string& name);   // SOF IN OUT SETUP SETUP_DATA0 ACK NAK STALL
const std::vector<std::string>& template_names();

std::string check(const Bytes& pkt);                     // 'CRC16 ok', 'CRC5 error', ...

Bytes prbs7_tx(std::size_t n, std::uint8_t state = 0x7F);
Bytes prbs7_packet(std::size_t length);
std::optional<Bytes> tx_packet(int pattern, int length = 0, const Bytes& user = {});

std::vector<int> line_bits(const Bytes& pkt, bool hs = true, bool sync = true);

}  // namespace afe::usb
