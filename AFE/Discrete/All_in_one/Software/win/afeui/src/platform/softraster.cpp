// softraster.cpp - see softraster.hpp
#include "platform/softraster.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "imgui.h"

#define STB_IMAGE_WRITE_IMPLEMENTATION
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wconversion"
#pragma GCC diagnostic ignored "-Wsign-conversion"
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#endif
#include "stb_image_write.h"
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

namespace afeui {

void Image::resize(int width, int height, std::uint32_t fill) {
    w = width;
    h = height;
    px.assign(static_cast<std::size_t>(w) * static_cast<std::size_t>(h), fill);
}

bool Image::save_png(const std::string& path) const {
    return stbi_write_png(path.c_str(), w, h, 4, px.data(), w * 4) != 0;
}

// ---------------------------------------------------------------- PNG reading (stored / zlib)
// The reference shots are written by stbi_write_png, so a small inflate suffices.
namespace {
struct Bits {
    const std::uint8_t* p;
    std::size_t n, pos = 0;
    std::uint32_t buf = 0;
    int cnt = 0;
    int bit() {
        if (!cnt) {
            if (pos >= n) throw 0;
            buf = p[pos++];
            cnt = 8;
        }
        int b = static_cast<int>(buf & 1u);
        buf >>= 1;
        --cnt;
        return b;
    }
    int bits(int k) {
        int v = 0;
        for (int i = 0; i < k; ++i) v |= bit() << i;
        return v;
    }
};
struct Huff {
    std::vector<int> counts, symbols;
    void build(const std::vector<int>& lens) {
        counts.assign(16, 0);
        for (int l : lens) counts[static_cast<std::size_t>(l)]++;
        counts[0] = 0;
        std::vector<int> offs(16, 0);
        for (int i = 1; i < 16; ++i) offs[static_cast<std::size_t>(i)] = offs[static_cast<std::size_t>(i - 1)] + counts[static_cast<std::size_t>(i - 1)];
        symbols.assign(lens.size(), 0);
        for (std::size_t s = 0; s < lens.size(); ++s)
            if (lens[s]) symbols[static_cast<std::size_t>(offs[static_cast<std::size_t>(lens[s])]++)] = static_cast<int>(s);
    }
    int decode(Bits& b) const {
        int code = 0, first = 0, index = 0;
        for (int len = 1; len < 16; ++len) {
            code |= b.bit();
            int count = counts[static_cast<std::size_t>(len)];
            if (code - count < first) return symbols[static_cast<std::size_t>(index + (code - first))];
            index += count;
            first += count;
            first <<= 1;
            code <<= 1;
        }
        throw 0;
    }
};
bool inflate(const std::uint8_t* p, std::size_t n, std::vector<std::uint8_t>& out) {
    static const int LB[] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
    static const int LE[] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
    static const int DB[] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
    static const int DE[] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
    try {
        Bits b{p + 2, n - 2};   // zlib header
        int last = 0;
        while (!last) {
            last = b.bit();
            int type = b.bits(2);
            if (type == 0) {
                b.cnt = 0;
                if (b.pos + 4 > b.n) return false;
                std::size_t len = b.p[b.pos] | (b.p[b.pos + 1] << 8);
                b.pos += 4;
                if (b.pos + len > b.n) return false;
                out.insert(out.end(), b.p + b.pos, b.p + b.pos + len);
                b.pos += len;
                continue;
            }
            Huff lit, dist;
            if (type == 1) {
                std::vector<int> l(288);
                for (int i = 0; i < 288; ++i) l[static_cast<std::size_t>(i)] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
                lit.build(l);
                dist.build(std::vector<int>(30, 5));
            } else if (type == 2) {
                int hlit = b.bits(5) + 257, hdist = b.bits(5) + 1, hclen = b.bits(4) + 4;
                static const int ORD[] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
                std::vector<int> cl(19, 0);
                for (int i = 0; i < hclen; ++i) cl[static_cast<std::size_t>(ORD[i])] = b.bits(3);
                Huff ch;
                ch.build(cl);
                std::vector<int> lens;
                while (static_cast<int>(lens.size()) < hlit + hdist) {
                    int sym = ch.decode(b);
                    if (sym < 16) lens.push_back(sym);
                    else if (sym == 16) { int prev = lens.back(); for (int r = 3 + b.bits(2); r; --r) lens.push_back(prev); }
                    else if (sym == 17) { for (int r = 3 + b.bits(3); r; --r) lens.push_back(0); }
                    else { for (int r = 11 + b.bits(7); r; --r) lens.push_back(0); }
                }
                lit.build(std::vector<int>(lens.begin(), lens.begin() + hlit));
                dist.build(std::vector<int>(lens.begin() + hlit, lens.end()));
            } else {
                return false;
            }
            while (true) {
                int sym = lit.decode(b);
                if (sym < 256) {
                    out.push_back(static_cast<std::uint8_t>(sym));
                } else if (sym == 256) {
                    break;
                } else {
                    sym -= 257;
                    int len = LB[sym] + b.bits(LE[sym]);
                    int ds = dist.decode(b);
                    std::size_t d = static_cast<std::size_t>(DB[ds] + b.bits(DE[ds]));
                    if (d > out.size()) return false;
                    std::size_t from = out.size() - d;
                    for (int i = 0; i < len; ++i) out.push_back(out[from + static_cast<std::size_t>(i)]);
                }
            }
        }
        return true;
    } catch (int) {
        return false;
    }
}
std::uint32_t be32(const std::uint8_t* p) {
    return (static_cast<std::uint32_t>(p[0]) << 24) | (static_cast<std::uint32_t>(p[1]) << 16) |
           (static_cast<std::uint32_t>(p[2]) << 8) | p[3];
}
}  // namespace

bool Image::load_png(const std::string& path, Image& out) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    std::vector<std::uint8_t> d;
    std::uint8_t buf[65536];
    std::size_t k;
    while ((k = std::fread(buf, 1, sizeof buf, f)) > 0) d.insert(d.end(), buf, buf + k);
    std::fclose(f);
    if (d.size() < 33 || std::memcmp(d.data(), "\x89PNG", 4) != 0) return false;
    int w = 0, h = 0;
    std::vector<std::uint8_t> idat;
    for (std::size_t p = 8; p + 8 <= d.size();) {
        std::uint32_t len = be32(&d[p]);
        std::string type(reinterpret_cast<const char*>(&d[p + 4]), 4);
        if (p + 12 + len > d.size()) return false;
        const std::uint8_t* c = &d[p + 8];
        if (type == "IHDR") {
            w = static_cast<int>(be32(c));
            h = static_cast<int>(be32(c + 4));
            if (c[8] != 8 || c[9] != 6 || c[12] != 0) return false;   // 8-bit RGBA, not interlaced
        } else if (type == "IDAT") {
            idat.insert(idat.end(), c, c + len);
        }
        p += 12 + len;
    }
    std::vector<std::uint8_t> raw;
    if (!w || !h || !inflate(idat.data(), idat.size(), raw)) return false;
    std::size_t stride = static_cast<std::size_t>(w) * 4;
    if (raw.size() < (stride + 1) * static_cast<std::size_t>(h)) return false;
    out.resize(w, h);
    std::vector<std::uint8_t> prev(stride, 0), cur(stride);
    for (int y = 0; y < h; ++y) {
        const std::uint8_t* row = &raw[static_cast<std::size_t>(y) * (stride + 1)];
        int ft = row[0];
        for (std::size_t x = 0; x < stride; ++x) {
            int a = x >= 4 ? cur[x - 4] : 0, b = prev[x], c = x >= 4 ? prev[x - 4] : 0, v = row[1 + x];
            int pr = 0;
            switch (ft) {
            case 0: pr = 0; break;
            case 1: pr = a; break;
            case 2: pr = b; break;
            case 3: pr = (a + b) / 2; break;
            case 4: {
                int pp = a + b - c, pa = std::abs(pp - a), pb = std::abs(pp - b), pc = std::abs(pp - c);
                pr = pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
                break;
            }
            default: return false;
            }
            cur[x] = static_cast<std::uint8_t>(v + pr);
        }
        std::memcpy(&out.px[static_cast<std::size_t>(y) * static_cast<std::size_t>(w)], cur.data(), stride);
        std::swap(prev, cur);
    }
    return true;
}

// ---------------------------------------------------------------- rasterizer
namespace {
inline std::uint32_t mul(std::uint32_t a, std::uint32_t b) {   // per channel a*b/255
    std::uint32_t r = 0;
    for (int s = 0; s < 32; s += 8) {
        std::uint32_t x = (a >> s) & 0xFF, y = (b >> s) & 0xFF;
        r |= ((x * y + 127) / 255) << s;
    }
    return r;
}
inline void blend(std::uint32_t& dst, std::uint32_t src) {
    std::uint32_t sa = src >> 24;
    if (sa == 0) return;
    if (sa == 255) {
        dst = src;
        return;
    }
    std::uint32_t out = 0;
    for (int s = 0; s < 24; s += 8) {
        std::uint32_t sc = (src >> s) & 0xFF, dc = (dst >> s) & 0xFF;
        out |= ((sc * sa + dc * (255 - sa) + 127) / 255) << s;
    }
    std::uint32_t da = dst >> 24;
    out |= (sa + (da * (255 - sa) + 127) / 255) << 24;
    dst = out;
}
inline std::uint32_t lerp_col(std::uint32_t c0, std::uint32_t c1, std::uint32_t c2, float w0, float w1, float w2) {
    if (c0 == c1 && c1 == c2) return c0;
    std::uint32_t r = 0;
    for (int s = 0; s < 32; s += 8) {
        float v = w0 * static_cast<float>((c0 >> s) & 0xFF) + w1 * static_cast<float>((c1 >> s) & 0xFF) +
                  w2 * static_cast<float>((c2 >> s) & 0xFF);
        r |= static_cast<std::uint32_t>(std::clamp(static_cast<int>(v + 0.5f), 0, 255)) << s;
    }
    return r;
}
// bilinear, clamped (the Direct3D 11 backend samples the font texture linearly; the
// anti-aliased lines of the modern skin depend on it)
std::uint32_t sample(const Texture& t, float u, float v) {
    float x = u * static_cast<float>(t.w) - 0.5f, y = v * static_cast<float>(t.h) - 0.5f;
    int x0 = static_cast<int>(std::floor(x)), y0 = static_cast<int>(std::floor(y));
    float fx = x - static_cast<float>(x0), fy = y - static_cast<float>(y0);
    auto at = [&](int xi, int yi) {
        xi = std::clamp(xi, 0, t.w - 1);
        yi = std::clamp(yi, 0, t.h - 1);
        return t.rgba[static_cast<std::size_t>(yi) * static_cast<std::size_t>(t.w) + static_cast<std::size_t>(xi)];
    };
    if (fx < 1e-3f && fy < 1e-3f) return at(x0, y0);   // texel centre (pixel-aligned glyphs): exact
    std::uint32_t c00 = at(x0, y0), c10 = at(x0 + 1, y0), c01 = at(x0, y0 + 1), c11 = at(x0 + 1, y0 + 1);
    std::uint32_t r = 0;
    for (int s = 0; s < 32; s += 8) {
        float a = static_cast<float>((c00 >> s) & 0xFF) * (1 - fx) + static_cast<float>((c10 >> s) & 0xFF) * fx;
        float b = static_cast<float>((c01 >> s) & 0xFF) * (1 - fx) + static_cast<float>((c11 >> s) & 0xFF) * fx;
        r |= static_cast<std::uint32_t>(std::clamp(static_cast<int>(a * (1 - fy) + b * fy + 0.5f), 0, 255)) << s;
    }
    return r;
}
}  // namespace

void render(const ImDrawData& dd, Image& img, const std::map<std::uint64_t, Texture>& textures) {
    const ImVec2 off = dd.DisplayPos;
    const ImVec2 sc = dd.FramebufferScale;
    for (int li = 0; li < dd.CmdListsCount; ++li) {
        const ImDrawList* dl = dd.CmdLists[li];
        for (const ImDrawCmd& cmd : dl->CmdBuffer) {
            if (cmd.UserCallback) continue;
            int cx0 = std::max(0, static_cast<int>(std::floor((cmd.ClipRect.x - off.x) * sc.x)));
            int cy0 = std::max(0, static_cast<int>(std::floor((cmd.ClipRect.y - off.y) * sc.y)));
            int cx1 = std::min(img.w, static_cast<int>(std::ceil((cmd.ClipRect.z - off.x) * sc.x)));
            int cy1 = std::min(img.h, static_cast<int>(std::ceil((cmd.ClipRect.w - off.y) * sc.y)));
            if (cx0 >= cx1 || cy0 >= cy1) continue;
            auto tit = textures.find(static_cast<std::uint64_t>(cmd.GetTexID()));
            const Texture* tex = tit == textures.end() ? nullptr : &tit->second;
            for (unsigned i = 0; i + 2 < cmd.ElemCount; i += 3) {
                const ImDrawVert* v[3];
                for (int k = 0; k < 3; ++k)
                    v[k] = &dl->VtxBuffer[static_cast<int>(cmd.VtxOffset + dl->IdxBuffer[static_cast<int>(cmd.IdxOffset + i) + k])];
                // fixed point, 8 sub-pixel bits; edge functions exact in 64 bit
                long long X[3], Y[3];
                for (int k = 0; k < 3; ++k) {
                    X[k] = std::llround(static_cast<double>((v[k]->pos.x - off.x) * sc.x) * 256.0);
                    Y[k] = std::llround(static_cast<double>((v[k]->pos.y - off.y) * sc.y) * 256.0);
                }
                long long area = (X[1] - X[0]) * (Y[2] - Y[0]) - (X[2] - X[0]) * (Y[1] - Y[0]);
                if (area == 0) continue;
                if (area < 0) {   // one winding: swap vertices 1 and 2
                    std::swap(X[1], X[2]);
                    std::swap(Y[1], Y[2]);
                    std::swap(v[1], v[2]);
                    area = -area;
                }
                // top-left rule: a pixel centre exactly on an edge belongs to the triangle only
                // for a top edge (horizontal, interior below) or a left edge
                auto bias = [&](int a0, int a1) {
                    long long dx = X[a1] - X[a0], dy = Y[a1] - Y[a0];
                    return (dy < 0 || (dy == 0 && dx > 0)) ? 0LL : -1LL;
                };
                long long b0 = bias(1, 2), b1 = bias(2, 0), b2 = bias(0, 1);
                int bx0 = std::max(cx0, static_cast<int>((std::min({X[0], X[1], X[2]}) >> 8)));
                int by0 = std::max(cy0, static_cast<int>((std::min({Y[0], Y[1], Y[2]}) >> 8)));
                int bx1 = std::min(cx1, static_cast<int>(((std::max({X[0], X[1], X[2]}) + 255) >> 8)) + 1);
                int by1 = std::min(cy1, static_cast<int>(((std::max({Y[0], Y[1], Y[2]}) + 255) >> 8)) + 1);
                const float inv = 1.0f / static_cast<float>(area);
                for (int py = by0; py < by1; ++py) {
                    long long fy = static_cast<long long>(py) * 256 + 128;
                    for (int px = bx0; px < bx1; ++px) {
                        long long fx = static_cast<long long>(px) * 256 + 128;
                        long long w0 = (X[2] - X[1]) * (fy - Y[1]) - (Y[2] - Y[1]) * (fx - X[1]);
                        long long w1 = (X[0] - X[2]) * (fy - Y[2]) - (Y[0] - Y[2]) * (fx - X[2]);
                        long long w2 = (X[1] - X[0]) * (fy - Y[0]) - (Y[1] - Y[0]) * (fx - X[0]);
                        if (w0 + b0 < 0 || w1 + b1 < 0 || w2 + b2 < 0) continue;
                        float f0 = static_cast<float>(w0) * inv, f1 = static_cast<float>(w1) * inv, f2 = static_cast<float>(w2) * inv;
                        std::uint32_t col = lerp_col(v[0]->col, v[1]->col, v[2]->col, f0, f1, f2);
                        if (tex && tex->rgba) {
                            float u = f0 * v[0]->uv.x + f1 * v[1]->uv.x + f2 * v[2]->uv.x;
                            float vv = f0 * v[0]->uv.y + f1 * v[1]->uv.y + f2 * v[2]->uv.y;
                            col = mul(col, sample(*tex, u, vv));
                        }
                        blend(img.px[static_cast<std::size_t>(py) * static_cast<std::size_t>(img.w) + static_cast<std::size_t>(px)], col);
                    }
                }
            }
        }
    }
}

long diff_pixels(const Image& a, const Image& b, int tol, Image* mask) {
    if (a.w != b.w || a.h != b.h) return -1;
    long n = 0;
    if (mask) mask->resize(a.w, a.h, 0xFF000000u);
    for (std::size_t i = 0; i < a.px.size(); ++i) {
        bool d = false;
        for (int s = 0; s < 32; s += 8)
            d |= std::abs(static_cast<int>((a.px[i] >> s) & 0xFF) - static_cast<int>((b.px[i] >> s) & 0xFF)) > tol;
        if (d) {
            ++n;
            if (mask) mask->px[i] = 0xFF0000FFu;
        } else if (mask) {
            mask->px[i] = 0xFF000000u | ((a.px[i] & 0x00FEFEFEu) >> 1);
        }
    }
    return n;
}

}  // namespace afeui
