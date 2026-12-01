// usb.cpp - see usb.hpp
#include "afe/usb.hpp"

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace afe::usb {

namespace {
const std::vector<std::pair<std::string, std::uint8_t>>& pids() {
    static const std::vector<std::pair<std::string, std::uint8_t>> p{
        {"OUT", std::uint8_t{0xE1}}, {"IN", std::uint8_t{0x69}}, {"SOF", std::uint8_t{0xA5}}, {"SETUP", std::uint8_t{0x2D}}, {"DATA0", std::uint8_t{0xC3}}, {"DATA1", std::uint8_t{0x4B}},
        {"DATA2", std::uint8_t{0x87}}, {"MDATA", std::uint8_t{0x0F}}, {"ACK", std::uint8_t{0xD2}}, {"NAK", std::uint8_t{0x5A}}, {"STALL", std::uint8_t{0x1E}}, {"NYET", std::uint8_t{0x96}},
        {"PRE", std::uint8_t{0x3C}}, {"SPLIT", std::uint8_t{0x78}}, {"PING", std::uint8_t{0xB4}}};
    return p;
}
bool is_data(const std::string& n) { return n == "DATA0" || n == "DATA1" || n == "DATA2" || n == "MDATA"; }
bool is_token(const std::string& n) {
    return n == "OUT" || n == "IN" || n == "SOF" || n == "SETUP" || n == "SPLIT" || n == "PING";
}
}  // namespace

std::uint8_t pid(const std::string& name) {
    for (const auto& [n, v] : pids())
        if (n == name) return v;
    throw std::invalid_argument("PID " + name);
}

std::string pid_name(std::uint8_t p) {
    if (p == 0x3C) return "PRE/ERR";
    for (const auto& [n, v] : pids())
        if (v == p) return n;
    return "?";
}

const Bytes& test_packet() {
    static const Bytes tp = [] {
        Bytes b{0xC3};
        b.insert(b.end(), 9, 0x00);
        b.insert(b.end(), 8, 0xAA);
        b.insert(b.end(), 8, 0xEE);
        b.push_back(0xFE);
        b.insert(b.end(), 11, 0xFF);
        for (int x : {0x7F, 0xBF, 0xDF, 0xEF, 0xF7, 0xFB, 0xFD, 0xFC, 0x7E, 0xBF, 0xDF, 0xEF, 0xF7, 0xFB, 0xFD, 0x7E,
                      0xB6, 0xCE})
            b.push_back(static_cast<std::uint8_t>(x));
        return b;
    }();
    return tp;
}

std::uint16_t crc16(const Bytes& data, std::size_t from, std::size_t to) {
    std::uint32_t c = 0xFFFF;
    to = std::min(to, data.size());
    for (std::size_t i = from; i < to; ++i) {
        c ^= data[i];
        for (int k = 0; k < 8; ++k) c = (c & 1) ? (c >> 1) ^ 0xA001 : c >> 1;
    }
    return static_cast<std::uint16_t>(c ^ 0xFFFF);
}

std::uint8_t crc5(std::uint32_t value11) {
    std::uint32_t c = 0x1F;
    for (int i = 0; i < 11; ++i) {
        std::uint32_t b = (value11 >> i) & 1;
        std::uint32_t fb = (c ^ b) & 1;
        c >>= 1;
        if (fb) c ^= 0x14;
    }
    return static_cast<std::uint8_t>(c ^ 0x1F);
}

bool crc5_ok(std::uint8_t b1, std::uint8_t b2) {
    std::uint32_t v = b1 | (static_cast<std::uint32_t>(b2) << 8);
    return crc5(v & 0x7FF) == (v >> 11);
}

Bytes token(const std::string& p, int addr, int endp) {
    std::uint32_t v = static_cast<std::uint32_t>(addr & 0x7F) | (static_cast<std::uint32_t>(endp & 0xF) << 7);
    v |= static_cast<std::uint32_t>(crc5(v)) << 11;
    return {pid(p), static_cast<std::uint8_t>(v & 0xFF), static_cast<std::uint8_t>(v >> 8)};
}

Bytes sof(int frame) {
    std::uint32_t v = static_cast<std::uint32_t>(frame) & 0x7FF;
    v |= static_cast<std::uint32_t>(crc5(v)) << 11;
    return {pid("SOF"), static_cast<std::uint8_t>(v & 0xFF), static_cast<std::uint8_t>(v >> 8)};
}

Bytes data(const std::string& p, const Bytes& payload) {
    std::uint16_t c = crc16(payload);
    Bytes out{pid(p)};
    out.insert(out.end(), payload.begin(), payload.end());
    out.push_back(static_cast<std::uint8_t>(c & 0xFF));
    out.push_back(static_cast<std::uint8_t>(c >> 8));
    return out;
}

Bytes handshake(const std::string& p) { return {pid(p)}; }

const std::vector<std::string>& template_names() {
    static const std::vector<std::string> n{"SOF", "IN", "OUT", "SETUP", "SETUP_DATA0", "ACK", "NAK", "STALL"};
    return n;
}

std::optional<Bytes> templ(const std::string& name) {
    if (name == "SOF") return sof(0x123);
    if (name == "IN") return token("IN", 1, 1);
    if (name == "OUT") return token("OUT", 1, 2);
    if (name == "SETUP") return token("SETUP", 0, 0);
    if (name == "SETUP_DATA0") return data("DATA0", {0x80, 0x06, 0x00, 0x01, 0x00, 0x00, 0x40, 0x00});
    if (name == "ACK" || name == "NAK" || name == "STALL") return handshake(name);
    return std::nullopt;
}

std::string check(const Bytes& pkt) {
    if (pkt.empty()) return "empty";
    std::uint8_t p = pkt[0];
    if ((p & 0x0F) != ((~p >> 4) & 0x0F)) return "PID error";
    std::string name = pid_name(p);
    if (is_data(name)) {
        if (pkt.size() < 3) return "short";
        std::uint16_t want = static_cast<std::uint16_t>(pkt[pkt.size() - 2] | (pkt[pkt.size() - 1] << 8));
        return crc16(pkt, 1, pkt.size() - 2) == want ? "CRC16 ok" : "CRC16 error";
    }
    if (is_token(name)) return pkt.size() == 3 && crc5_ok(pkt[1], pkt[2]) ? "CRC5 ok" : "CRC5 error";
    return pkt.size() == 1 ? "ok" : "length error";
}

Bytes prbs7_tx(std::size_t n, std::uint8_t state) {
    Bytes out;
    out.reserve(n);
    std::uint32_t x = state;
    for (std::size_t k = 0; k < n; ++k) {
        std::uint32_t o = 0;
        for (int i = 0; i < 8; ++i) {
            o |= ((x >> 6) & 1) << i;
            x = ((x << 1) & 0x7F) | (((x >> 6) ^ (x >> 5)) & 1);
        }
        out.push_back(static_cast<std::uint8_t>(o));
    }
    return out;
}

Bytes prbs7_packet(std::size_t length) { return data("DATA0", prbs7_tx(length)); }

std::optional<Bytes> tx_packet(int pattern, int length, const Bytes& user) {
    if (pattern == 0 || pattern == 6 || pattern == 7) return test_packet();
    if (pattern == 1) {
        std::size_t n = length == 0 ? 1 : static_cast<std::size_t>(std::min(64, length));
        Bytes b(user.begin(), user.begin() + static_cast<std::ptrdiff_t>(std::min(n, user.size())));
        b.resize(n, 0);
        return b;
    }
    if (pattern == 5) return prbs7_packet(static_cast<std::size_t>(length));
    return std::nullopt;
}

std::vector<int> line_bits(const Bytes& pkt, bool hs, bool sync) {
    std::vector<int> stuffed;
    if (sync) {
        stuffed.insert(stuffed.end(), hs ? 31 : 7, 0);
        stuffed.push_back(1);
    }
    int ones = 0;
    for (auto byte : pkt) {
        for (int i = 0; i < 8; ++i) {
            int b = (byte >> i) & 1;
            stuffed.push_back(b);
            if (b) {
                if (++ones == 6) {
                    stuffed.push_back(0);
                    ones = 0;
                }
            } else {
                ones = 0;
            }
        }
    }
    int level = 1;   // idle J
    std::vector<int> out;
    out.reserve(stuffed.size() + 8);
    for (int b : stuffed) {
        if (b == 0) level ^= 1;
        out.push_back(level);
    }
    if (hs) {
        const int eop[8] = {0, 1, 1, 1, 1, 1, 1, 1};   // NRZI data of the HS EOP, no stuffing
        for (int b : eop) {
            if (b == 0) level ^= 1;
            out.push_back(level);
        }
    }
    return out;
}

}  // namespace afe::usb
