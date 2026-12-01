// main_shots.cpp - afeui_shots: the UI without a display.  Every scene sets up the
// application against emulated boards (no thread: the workers are pumped once per frame,
// so the emulator runs on its virtual clock and every run gives the same pixels), renders
// a few frames with the software rasterizer and writes <scene>.png.
//
//   afeui_shots --out build/shots                         render every scene
//   afeui_shots --out build/shots --compare win/afeui/shots   ... and compare (skin review, CI)
//   afeui_shots --out build/shots --update win/afeui/shots    ... and replace the references
//   afeui_shots --scene tx_311 --out /tmp/s               one scene
//
// Exit code 0 and "SHOTS OK" when every compared shot matches (--tol: pixels allowed to
// differ per shot, default 0).
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "afe/results.hpp"
#include "app/app.hpp"
#include "imgui.h"
#include "implot.h"
#include "platform/softraster.hpp"

namespace fs = std::filesystem;
using afeui::App;

namespace {

struct Scene {
    std::string name;
    afeui::skin::Kind kind;
    int scale;
    int w, h;
    std::function<void(App&)> setup;    // before the first frame
    std::function<void(App&)> settle;   // after the first frames (jobs done), before the shot
    int frames = 6;
    std::function<void(App&)> last = nullptr;   // two frames after settle (z-order of new windows)
};

afeui::Connection emu(int seed, double ppm = 0) {
    afeui::Connection c;
    c.kind = afeui::Connection::Kind::Emulator;
    c.seed = seed;
    c.ppm = ppm;
    return c;
}

void place(App& app, const std::string& id, float x, float y, float w, float h) {
    if (afeui::Window* win = app.find(id)) {
        win->st.place = true;
        win->st.place_pos = ImVec2(afeui::skin::px(x), afeui::skin::px(y));
        win->st.place_size = ImVec2(afeui::skin::px(w), afeui::skin::px(h));
        win->st.focus = true;
    }
}

void close_groups(App& app) {
    for (auto& w : app.windows)
        if (w->id.rfind("group:", 0) == 0) w->st.minimized = true;
}

// the first window whose id starts with prefix
afeui::Window* first(App& app, const std::string& prefix) {
    for (auto& w : app.windows)
        if (w->id.rfind(prefix, 0) == 0) return w.get();
    return nullptr;
}

std::vector<Scene> scenes() {
    using K = afeui::skin::Kind;
    auto connect_a = [](App& app) { app.connect(0, emu(1, 12)); };
    std::vector<Scene> s;
    // Program Manager main window with the groups, a block window and the status bar
    s.push_back({"main_311", K::Win311, 1, 1024, 768, [=](App& app) {
                     connect_a(app);
                     app.connect(1, emu(2, -25));
                     app.open_block("A", "TX");
                 },
                 [](App& app) {
                     place(app, "group:main", 8, 8, 430, 210);
                     place(app, "group:procedures", 8, 226, 430, 210);
                     place(app, "A:TX", 450, 8, 560, 640);
                 }});
    s.push_back({"tx_311", K::Win311, 1, 1024, 768, [=](App& app) {
                     connect_a(app);
                     app.open_block("A", "TX");
                     app.board("A").post("preset", [](afeui::BoardCtx& c) { c.s().tx().preset("hs_test_packet"); });
                 },
                 [](App& app) {
                     close_groups(app);
                     place(app, "A:TX", 8, 8, 600, 690);
                     app.open_packet_editor("A");
                     place(app, "A:packet", 520, 300, 480, 360);
                 }});
    s.push_back({"rx_capture_311", K::Win311, 1, 1024, 768, [=](App& app) {
                     connect_a(app);
                     app.board("A").post("TX + capture", [](afeui::BoardCtx& c) {
                         c.s().tx().preset("hs_test_packet");
                         c.s().block("TX").set("TERM", {{"HS_TERM_EN", afe::FieldValue(std::int64_t{1})}});
                     });
                     afe::Json a = afe::Json::object();
                     a["save_capture"] = false;
                     app.run_function("A", "rx_capture_decode", a, "X4 capture");
                 },
                 [](App& app) {
                     close_groups(app);
                     for (auto& w : app.windows)
                         if (w->id.rfind("result:", 0) == 0) w->st.minimized = true;
                     app.open_block("A", "RX");
                     place(app, "A:RX", 8, 8, 540, 600);
                 },
                 8,
                 [](App& app) {
                     if (auto* c = first(app, "capture:")) place(app, c->id, 300, 150, 710, 540);
                 }});
    s.push_back({"pll_311", K::Win311, 1, 1024, 768, [=](App& app) {
                     connect_a(app);
                     app.board("A").emu_switch(2);
                     afe::Json a = afe::Json::object();
                     a["step"] = 200;
                     app.run_function("A", "pll_vco_curve", a, "P5 VCO curve");
                 },
                 [](App& app) {
                     close_groups(app);
                     app.open_block("A", "PLL");
                     place(app, "A:PLL", 8, 8, 560, 680);
                 },
                 24,
                 [](App& app) {
                     if (auto* r = first(app, "result:")) place(app, r->id, 430, 200, 580, 480);
                 }});
    s.push_back({"cdr_311", K::Win311, 1, 1024, 768, [=](App& app) {
                     connect_a(app);
                     app.board("A").emu_switch(3);
                     app.board("A").post("CDR on", [](afeui::BoardCtx& c) {
                         auto& d = c.s().cdr();
                         d.enable(true);
                         d.set_txmode("HS_PACKETS");
                         d.set_data_source("fpga");
                     });
                 },
                 [](App& app) {
                     close_groups(app);
                     app.open_block("A", "CDR");
                     place(app, "A:CDR", 8, 8, 520, 640);
                     app.open_dashboard();
                     place(app, "dashboard", 536, 8, 480, 640);
                 },
                 10});
    s.push_back({"console_311", K::Win311, 1, 1024, 768, [=](App& app) {
                     connect_a(app);
                     app.open_console("A");
                     app.open_log("A");
                 },
                 [](App& app) {
                     close_groups(app);
                     place(app, "A:console", 8, 8, 700, 470);
                     place(app, "A:log", 200, 400, 816, 290);
                 }});
    s.push_back({"dialog_311", K::Win311, 1, 1024, 768, [=](App& app) { connect_a(app); },
                 [](App& app) { app.ask_function("A", "squelch_sweep"); }});
    s.push_back({"main_modern", K::Win311, 1, 1024, 768, [=](App& app) {
                     app.request_skin(K::Modern, 1);   // the Options menu path
                     connect_a(app);
                     app.open_block("A", "TX");
                 },
                 [](App& app) {
                     place(app, "group:main", 8, 8, 430, 230);
                     place(app, "group:procedures", 8, 246, 430, 230);
                     place(app, "A:TX", 450, 8, 566, 680);
                 }});
    s.push_back({"pll_modern", K::Modern, 1, 1024, 768, [=](App& app) {
                     connect_a(app);
                     app.board("A").emu_switch(2);
                     afe::Json a = afe::Json::object();
                     a["step"] = 200;
                     app.run_function("A", "pll_vco_curve", a, "P5 VCO curve");
                 },
                 [](App& app) {
                     close_groups(app);
                     app.open_block("A", "PLL");
                     place(app, "A:PLL", 8, 8, 560, 690);
                 },
                 24,
                 [](App& app) {
                     if (auto* r = first(app, "result:")) place(app, r->id, 430, 200, 580, 480);
                 }});
    s.push_back({"tx_311_x2", K::Win311, 2, 1600, 1200, [=](App& app) {
                     connect_a(app);
                     app.open_block("A", "TX");
                 },
                 [](App& app) {
                     close_groups(app);
                     place(app, "A:TX", 8, 8, 600, 560);
                 }});
    // S6: the procedure runner (Q1) with the TX bring-up list
    s.push_back({"runner_311", K::Win311, 1, 1024, 768, [=](App& app) {
                     connect_a(app);
                     app.open_runner("A", "tx_bringup");
                 },
                 [](App& app) {
                     close_groups(app);
                     if (auto* r = first(app, "A:run:")) place(app, r->id, 8, 8, 1000, 700);
                 }});
    // S6: Russian - calibration database (Q4) and the help viewer
    s.push_back({"calib_ru", K::Win311, 1, 1024, 768, [=](App& app) {
                     app.request_lang("ru");
                     connect_a(app);
                     app.board("A").post("calibration", [](afeui::BoardCtx& c) {
                         const std::string T0 = "2026-12-01T09:00:00+00:00";   // fixed: the shot must not change
                         c.s().cal.set("rx.sq_ratio", afe::Json(0.512), "X-2", T0);
                         c.s().cal.set("rx.v_sq_code", afe::Json(1324), "X-2", T0);
                         c.s().cal.set("pll.v480_V", afe::Json(3.05), "P5", T0);
                         c.s().cal.set("cdr.va_480_mV", afe::Json(2650), "D5", T0);
                         c.s().cal.set("pll.v480_V", afe::Json(3.07), "operator", "2026-12-01T10:20:00+00:00");
                     });
                     app.open_calibration("A");
                 },
                 [](App& app) {
                     close_groups(app);
                     place(app, "A:calib", 8, 8, 640, 440);
                     app.open_help("calibration");
                 },
                 6,
                 [](App& app) { place(app, "help", 420, 260, 596, 450); }});
    // S6: Russian TX block (decimal comma, Cyrillic in the font atlas)
    s.push_back({"tx_ru", K::Win311, 1, 1024, 768, [=](App& app) {
                     app.request_lang("ru");
                     connect_a(app);
                     app.open_block("A", "TX");
                 },
                 [](App& app) {
                     place(app, "group:main", 8, 8, 430, 260);
                     place(app, "group:procedures", 8, 276, 430, 210);
                     place(app, "A:TX", 450, 8, 566, 690);
                 }});
    // S6: pseudo-language - every text longer and bracketed: clipped layouts show
    s.push_back({"main_qps", K::Win311, 1, 1024, 768, [=](App& app) {
                     app.request_lang("qps");
                     connect_a(app);
                     app.open_block("A", "TX");
                 },
                 [](App& app) {
                     place(app, "group:main", 8, 8, 430, 260);
                     place(app, "group:procedures", 8, 276, 430, 210);
                     place(app, "A:TX", 450, 8, 566, 690);
                 }});
    return s;
}

struct Renderer {
    std::map<std::uint64_t, afeui::Texture> tex;
    std::vector<std::uint32_t> font;
    void upload_font() {
        ImGuiIO& io = ImGui::GetIO();
        unsigned char* px = nullptr;
        int w = 0, h = 0;
        io.Fonts->GetTexDataAsRGBA32(&px, &w, &h);
        font.assign(reinterpret_cast<std::uint32_t*>(px), reinterpret_cast<std::uint32_t*>(px) + static_cast<std::size_t>(w) * static_cast<std::size_t>(h));
        io.Fonts->SetTexID(static_cast<ImTextureID>(1));
        tex[1] = afeui::Texture{w, h, font.data()};
    }
};

bool run_scene(const Scene& sc, const std::string& font_dir, const std::string& out, afeui::Image& img) {
    ImGuiContext* ctx = ImGui::CreateContext();
    ImPlotContext* pctx = ImPlot::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
    io.DisplaySize = ImVec2(static_cast<float>(sc.w), static_cast<float>(sc.h));
    io.DeltaTime = 1.0f / 60.0f;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasVtxOffset;
    bool ok = true;
    {
        App::Options o;
        o.font_dir = font_dir;
        o.outdir = "";   // nothing saved: the shots must not depend on file names or times
        o.threaded = false;
        o.caption = true;
        App app(o);
        app.apply_skin(sc.kind, sc.scale);
        Renderer r;
        r.upload_font();
        app.take_font_changed();
        sc.setup(app);
        for (int f = 0; f < sc.frames + 4; ++f) {
            if (f == sc.frames && sc.settle) sc.settle(app);
            if (f == sc.frames + 2 && sc.last) sc.last(app);
            io.MousePos = ImVec2(-FLT_MAX, -FLT_MAX);
            ImGui::NewFrame();
            app.frame();
            ImGui::Render();
            app.end_frame();
            if (app.take_font_changed()) r.upload_font();
        }
        img.resize(sc.w, sc.h, 0xFF808080u);
        afeui::render(*ImGui::GetDrawData(), img, r.tex);
        std::string path = out + "/" + sc.name + ".png";
        if (!img.save_png(path)) {
            std::fprintf(stderr, "cannot write %s\n", path.c_str());
            ok = false;
        }
    }
    ImPlot::DestroyContext(pctx);
    ImGui::DestroyContext(ctx);
    return ok;
}

}  // namespace

int main(int argc, char** argv) {
    std::string out = "shots", compare, update, only, font_dir = afe::software_dir() + "/shared/fonts";
    long tol = 0;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        auto next = [&]() -> std::string { return i + 1 < argc ? argv[++i] : ""; };
        if (a == "--out") out = next();
        else if (a == "--compare") compare = next();
        else if (a == "--update") update = next();
        else if (a == "--scene") only = next();
        else if (a == "--fonts") font_dir = next();
        else if (a == "--tol") tol = std::stol(next());
        else {
            std::fprintf(stderr, "usage: afeui_shots [--out DIR] [--compare REFDIR | --update REFDIR] [--scene NAME] [--tol N]\n");
            return 2;
        }
    }
    fs::create_directories(out);
    std::vector<std::string> bad;
    int n = 0;
    for (const auto& sc : scenes()) {
        if (!only.empty() && sc.name != only) continue;
        ++n;
        afeui::Image img;
        if (!run_scene(sc, font_dir, out, img)) {
            bad.push_back(sc.name + " (render)");
            continue;
        }
        std::printf("%-16s %dx%d\n", sc.name.c_str(), sc.w, sc.h);
        if (!update.empty()) {
            fs::create_directories(update);
            fs::copy_file(out + "/" + sc.name + ".png", update + "/" + sc.name + ".png", fs::copy_options::overwrite_existing);
        } else if (!compare.empty()) {
            afeui::Image ref, mask;
            std::string rp = compare + "/" + sc.name + ".png";
            if (!afeui::Image::load_png(rp, ref)) {
                bad.push_back(sc.name + " (no reference " + rp + ")");
                continue;
            }
            long d = afeui::diff_pixels(img, ref, 0, &mask);
            if (d < 0 || d > tol) {
                mask.save_png(out + "/" + sc.name + ".diff.png");
                bad.push_back(sc.name + (d < 0 ? " (size differs)" : " (" + std::to_string(d) + " pixels differ)"));
            }
        }
    }
    if (n == 0) {
        std::fprintf(stderr, "no scene %s\n", only.c_str());
        return 2;
    }
    if (!bad.empty()) {
        std::printf("SHOTS DIFFER:");
        for (const auto& b : bad) std::printf(" %s;", b.c_str());
        std::printf("\n");
        return 1;
    }
    std::printf(compare.empty() ? "SHOTS WRITTEN (%d)\n" : "SHOTS OK (%d)\n", n);
    return 0;
}
