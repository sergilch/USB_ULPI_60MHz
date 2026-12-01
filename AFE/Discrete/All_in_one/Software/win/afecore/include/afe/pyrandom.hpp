// pyrandom.hpp - CPython's random.Random, bit for bit: MT19937 seeded by init_by_array
// from the integer seed, random() with 53 bits, gauss() with its cached second value,
// getrandbits / randrange / choice.  The emulator uses it so that its transcripts equal
// the Python emulator's (SOFTWARE_PLAN.md 8: parity).
#pragma once
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <vector>

namespace afe {

class PyRandom {
public:
    explicit PyRandom(std::uint64_t seed = 0) { this->seed(seed); }

    void seed(std::uint64_t s) {
        // CPython: key = 32-bit words of abs(seed), little-endian; at least one word
        std::vector<std::uint32_t> key;
        do {
            key.push_back(static_cast<std::uint32_t>(s & 0xFFFFFFFFu));
            s >>= 32;
        } while (s);
        init_by_array(key);
        gauss_next_.reset();
    }

    std::uint32_t genrand_uint32() {
        static constexpr std::uint32_t MAG01[2] = {0x0u, 0x9908b0dfu};
        if (mti_ >= N) {
            int kk = 0;
            for (; kk < N - M; ++kk) {
                std::uint32_t y = (mt_[kk] & UPPER) | (mt_[kk + 1] & LOWER);
                mt_[kk] = mt_[kk + M] ^ (y >> 1) ^ MAG01[y & 1u];
            }
            for (; kk < N - 1; ++kk) {
                std::uint32_t y = (mt_[kk] & UPPER) | (mt_[kk + 1] & LOWER);
                mt_[kk] = mt_[kk + (M - N)] ^ (y >> 1) ^ MAG01[y & 1u];
            }
            std::uint32_t y = (mt_[N - 1] & UPPER) | (mt_[0] & LOWER);
            mt_[N - 1] = mt_[M - 1] ^ (y >> 1) ^ MAG01[y & 1u];
            mti_ = 0;
        }
        std::uint32_t y = mt_[mti_++];
        y ^= (y >> 11);
        y ^= (y << 7) & 0x9d2c5680u;
        y ^= (y << 15) & 0xefc60000u;
        y ^= (y >> 18);
        return y;
    }

    double random() {
        std::uint32_t a = genrand_uint32() >> 5, b = genrand_uint32() >> 6;
        return (a * 67108864.0 + b) * (1.0 / 9007199254740992.0);
    }

    std::uint64_t getrandbits(int k) {
        if (k <= 0) return 0;
        if (k <= 32) return genrand_uint32() >> (32 - k);
        if (k > 64) throw std::invalid_argument("getrandbits: k <= 64 here");
        std::uint64_t lo = genrand_uint32();
        std::uint64_t hi = genrand_uint32() >> (64 - k);
        return lo | (hi << 32);
    }

    // _randbelow_with_getrandbits
    std::uint64_t randbelow(std::uint64_t n) {
        if (n == 0) return 0;
        int k = 0;
        for (std::uint64_t v = n; v; v >>= 1) ++k;   // n.bit_length()
        std::uint64_t r = getrandbits(k);
        while (r >= n) r = getrandbits(k);
        return r;
    }
    std::uint64_t randrange(std::uint64_t stop) { return randbelow(stop); }
    template <class T>
    const T& choice(const std::vector<T>& seq) {
        if (seq.empty()) throw std::out_of_range("choice from an empty sequence");
        return seq[static_cast<std::size_t>(randbelow(seq.size()))];
    }

    double gauss(double mu = 0.0, double sigma = 1.0) {
        double z;
        if (gauss_next_) {
            z = *gauss_next_;
            gauss_next_.reset();
        } else {
            double x2pi = random() * TWOPI;
            double g2rad = std::sqrt(-2.0 * std::log(1.0 - random()));
            z = std::cos(x2pi) * g2rad;
            gauss_next_ = std::sin(x2pi) * g2rad;
        }
        return mu + z * sigma;
    }

private:
    static constexpr int N = 624, M = 397;
    static constexpr std::uint32_t UPPER = 0x80000000u, LOWER = 0x7fffffffu;
    static constexpr double TWOPI = 2.0 * 3.141592653589793;

    void init_genrand(std::uint32_t s) {
        mt_[0] = s;
        for (mti_ = 1; mti_ < N; ++mti_)
            mt_[mti_] = 1812433253u * (mt_[mti_ - 1] ^ (mt_[mti_ - 1] >> 30)) + static_cast<std::uint32_t>(mti_);
    }
    void init_by_array(const std::vector<std::uint32_t>& key) {
        init_genrand(19650218u);
        int i = 1, j = 0;
        const int kl = static_cast<int>(key.size());
        for (int k = N > kl ? N : kl; k; --k) {
            mt_[i] = (mt_[i] ^ ((mt_[i - 1] ^ (mt_[i - 1] >> 30)) * 1664525u)) + key[j] + static_cast<std::uint32_t>(j);
            ++i;
            ++j;
            if (i >= N) {
                mt_[0] = mt_[N - 1];
                i = 1;
            }
            if (j >= kl) j = 0;
        }
        for (int k = N - 1; k; --k) {
            mt_[i] = (mt_[i] ^ ((mt_[i - 1] ^ (mt_[i - 1] >> 30)) * 1566083941u)) - static_cast<std::uint32_t>(i);
            ++i;
            if (i >= N) {
                mt_[0] = mt_[N - 1];
                i = 1;
            }
        }
        mt_[0] = 0x80000000u;
        mti_ = N;
    }

    std::array<std::uint32_t, N> mt_{};
    int mti_ = N + 1;
    std::optional<double> gauss_next_;
};

}  // namespace afe
