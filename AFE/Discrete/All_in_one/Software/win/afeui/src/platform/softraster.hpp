// softraster.hpp - renders Dear ImGui draw data into an RGBA image on the CPU.
// Used by afeui_shots (headless screenshots, CI) - not by the Windows program.
// Triangles are filled at pixel centres (top-left rule, 8-bit sub-pixel fixed point),
// textures sampled bilinearly as the Direct3D 11 backend does,
// colours blended source-over; with anti-aliasing off (the 3.11 skin) the result is
// pixel exact and the same on every machine.
#pragma once
#include <cstdint>
#include <map>
#include <string>
#include <vector>

struct ImDrawData;

namespace afeui {

struct Image {
    int w = 0, h = 0;
    std::vector<std::uint32_t> px;   // 0xAABBGGRR (RGBA bytes in memory)
    void resize(int width, int height, std::uint32_t fill = 0xFF000000u);
    bool save_png(const std::string& path) const;
    static bool load_png(const std::string& path, Image& out);
};

struct Texture {
    int w = 0, h = 0;
    const std::uint32_t* rgba = nullptr;
};

// textures by ImTextureID value
void render(const ImDrawData& dd, Image& img, const std::map<std::uint64_t, Texture>& textures);

// pixels that differ by more than `tol` in any channel
long diff_pixels(const Image& a, const Image& b, int tol = 0, Image* mask = nullptr);

}  // namespace afeui
