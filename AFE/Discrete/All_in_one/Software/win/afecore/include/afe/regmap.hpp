// regmap.hpp - run-time lookups on the generated register map (regmap_gen.hpp),
// the C++ side of proto/afebench/regmap.py: names, enum codes, address decode.
#pragma once
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

#include "afe/regmap_gen.hpp"

namespace afe::regmap {

class RegmapError : public std::out_of_range {
public:
    using std::out_of_range::out_of_range;
};

inline const Block& block(std::string_view name) {
    for (const auto& b : blocks)
        if (b.name == name) return b;
    throw RegmapError("no block " + std::string(name));
}
inline const Block* block_by_id(std::uint8_t id) {
    for (const auto& b : blocks)
        if (b.id == id) return &b;
    return nullptr;
}
inline const Register& reg(const Block& b, std::string_view name) {
    if (const Register* r = find_register(b, name)) return *r;
    throw RegmapError(std::string(b.name) + " has no register " + std::string(name));
}
inline const Field& field(const Register& r, std::string_view name) {
    for (const auto& f : r.fields)
        if (f.name == name) return f;
    throw RegmapError(std::string(r.name) + " has no field " + std::string(name));
}
inline std::uint32_t field_width(const Field& f) { return f.msb - f.lsb + 1u; }

// enum name -> code (throws when the field has no such value)
inline std::uint32_t code(const Field& f, std::string_view enum_name) {
    for (const auto& e : f.enums)
        if (e.name == enum_name) return e.value;
    throw RegmapError(std::string(f.name) + " has no value " + std::string(enum_name));
}
// raw -> enum name, or the number as text
inline std::string label(const Field& f, std::uint32_t raw) {
    for (const auto& e : f.enums)
        if (e.value == raw) return std::string(e.name);
    return std::to_string(raw);
}
// put with a range check (proto Field.put raises ValueError on overflow)
inline std::uint32_t put_checked(const Field& f, std::uint32_t v, std::uint32_t fv) {
    if (field_width(f) < 32 && fv >= (1u << field_width(f)))
        throw std::invalid_argument(std::string(f.name) + ": " + std::to_string(fv) + " does not fit " +
                          std::to_string(field_width(f)) + " bits");
    return f.put(v, fv);
}
// the stored part of a value: what a read-modify-write may write back
inline std::uint32_t rmw_base(const Register& r, std::uint32_t v) { return v & r.rw_mask(); }

// (register, byte index) at a byte address, decode aliases applied; {nullptr, 0} if unmapped
inline std::pair<const Register*, int> at(const Block& b, std::uint32_t addr) {
    std::uint32_t a = addr & ((1u << b.addr_bits) - 1u);
    for (const auto& r : b.registers) {
        const std::uint32_t lo = r.addr, hi = lo + r.nbytes();   // unsigned throughout (MSVC C4018)
        if (lo <= a && a < hi) return {&r, static_cast<int>(a - lo)};
    }
    return {nullptr, 0};
}

inline bool has_capture(const Block& b) { return b.letter == 'R'; }
inline constexpr std::uint32_t mask_bits(int width) { return width >= 32 ? 0xFFFFFFFFu : ((1u << width) - 1u); }

}  // namespace afe::regmap
