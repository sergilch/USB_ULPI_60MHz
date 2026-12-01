// rxdecode.hpp - RX capture decoder (X5), comparison (X7), digital eye (X12), FS / LS
// decoding (Y6) and the interleave skew (X-1); port of proto/afebench/rxdecode.py with the
// same numbers (Python rounding: half to even).  Capture word = {dc, sq, s, m}, each byte
// 8 samples, bit 0 oldest.
#pragma once
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "afe/json.hpp"
#include "afe/usb.hpp"

namespace afe::rxdecode {

inline constexpr double SAMPLE_NS = 1e3 / 1920.0;
inline constexpr double SQ_NS = 1e3 / 960.0;
inline constexpr double P_NOM = 4.0;
inline constexpr double TAP_PS = 78.125;

using Words = std::vector<std::uint32_t>;
using Meta = std::vector<std::pair<std::string, std::string>>;   // header order kept

std::string meta_get(const Meta& m, const std::string& key, const std::string& dflt = "");
std::pair<Words, Meta> load(const std::string& path);
void save(const std::string& path, const Words& words, const Meta& meta);

struct Streams {
    std::vector<std::uint8_t> x, sq, dc;
};
Streams streams(const Words& words, bool slave_first = true);

struct Burst {
    std::size_t first_edge, last_edge;
    std::vector<int> bits;
};
std::vector<Burst> recover(const std::vector<std::uint8_t>& x, int idle_bits = 12, std::vector<double>* centres = nullptr);

struct Decoded {
    std::optional<usb::Bytes> data;   // nullopt: no packet
    std::string status;
};
Decoded decode_line(const std::vector<int>& bits);
Decoded decode_fsls_bits(const std::vector<int>& bits);

struct Packet {
    double t_ns = 0;
    int bits = 0;
    std::optional<std::string> pid;
    std::optional<usb::Bytes> bytes;
    std::string status;
    std::optional<double> t_on_ns, t_off_ns;
    std::vector<double> disc_ns;
    std::optional<double> rate_mbps;   // FS / LS only
    bool fsls = false;
    Json to_json() const;
};

std::vector<Packet> analyse(const Words& words, const Meta& meta);
double fsls_spb(const std::string& speed);   // FS 160, LS 1280 samples per bit
std::vector<Packet> analyse_fsls(const Words& words, const Meta& meta, const std::string& speed = "FS",
                                 int idle_bits = 8);
bool good(const Packet& p);

struct CompareRow {
    double t_ns;
    std::string status;
    bool match;
    std::vector<int> bytes_wrong;
    int bit_errors;
};
struct Comparison {
    int found, decoded, expected;
    bool in_order;
    std::vector<CompareRow> packets;
    int bit_errors;
    Json to_json() const;
};
Comparison compare(const std::vector<Packet>& res, const std::vector<usb::Bytes>& expected);

struct Interleave {
    int edges;
    std::optional<double> odd_fraction, skew_ps, tap_s_estimate;
    Json to_json() const;
};
Interleave interleave(const Words& words, const Meta& meta);

struct Eye {
    int edges;
    std::vector<int> hist;
    std::optional<double> pp_ps, rms_ps, mean_ui;
    double ui_ps;
    Json to_json() const;
};
Eye digital_eye(const Words& words, const Meta& meta, int bins = 32);

}  // namespace afe::rxdecode
