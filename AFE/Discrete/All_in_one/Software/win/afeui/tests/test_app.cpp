// test_app.cpp - the App's frame loop with ImGui, headless (no renderer):
// windows opened from inside another window's body (the desktop icons), and the
// debug action log.
#include <gtest/gtest.h>

#include <cfloat>
#include <filesystem>
#include <fstream>
#include <sstream>

#include "afe/results.hpp"
#include "app/actionlog.hpp"
#include "app/app.hpp"
#include "imgui.h"
#include "implot.h"

namespace fs = std::filesystem;
using afeui::App;

namespace {

// an ImGui + ImPlot context and an App that runs frames without drawing them
class Headless : public ::testing::Test {
protected:
    void SetUp() override {
        ctx_ = ImGui::CreateContext();
        pctx_ = ImPlot::CreateContext();
        ImGuiIO& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.LogFilename = nullptr;
        io.DisplaySize = ImVec2(1024, 768);
        io.DeltaTime = 1.0f / 60.0f;
        App::Options o;
        o.font_dir = afe::software_dir() + "/shared/fonts";
        o.threaded = false;
        app_ = std::make_unique<App>(o);
        atlas();
    }
    void TearDown() override {
        app_.reset();
        ImPlot::DestroyContext(pctx_);
        ImGui::DestroyContext(ctx_);
    }
    void atlas() {
        unsigned char* px = nullptr;
        int w = 0, h = 0;
        ImGui::GetIO().Fonts->GetTexDataAsRGBA32(&px, &w, &h);
        ImGui::GetIO().Fonts->SetTexID(static_cast<ImTextureID>(1));
        app_->take_font_changed();
    }
    void frames(int n) {
        for (int i = 0; i < n; ++i) {
            ImGui::GetIO().MousePos = ImVec2(-FLT_MAX, -FLT_MAX);
            ImGui::NewFrame();
            app_->frame();
            ImGui::Render();
            app_->end_frame();
            if (app_->take_font_changed()) atlas();
        }
    }
    void press(ImGuiKey mod, ImGuiKey key) {   // through the event queue, as the Win32 backend does
        ImGuiIO& io = ImGui::GetIO();
        io.AddKeyEvent(mod, true);
        io.AddKeyEvent(key, true);
        frames(3);
        io.AddKeyEvent(key, false);
        io.AddKeyEvent(mod, false);
        frames(3);
    }
    ImGuiContext* ctx_ = nullptr;
    ImPlotContext* pctx_ = nullptr;
    std::unique_ptr<App> app_;
};

// opens windows from its body, as the icons of the Main group do
class Opener : public afeui::Window {
public:
    explicit Opener(int* calls) : Window("test:opener", ""), calls_(calls) {}
    std::string title() const override { return "opener"; }
    void body(App& app) override {
        if ((*calls_)++ != 1) return;   // the second frame: the windows vector grows inside the loop
        app.open_help("index");
        app.open_dashboard();
        app.open_log("A");
        app.open_console("A");
        app.open_calibration("A");
        app.open_runner("A", "tx_bringup");
        app.open_help("index");   // again: the existing window, not a second one
        for (int i = 0; i < 40; ++i) app.open_block(i % 2 ? "A" : "B", i % 4 < 2 ? "TX" : "RX");
    }

private:
    int* calls_;
};

}  // namespace

TEST_F(Headless, WindowsOpenedFromAWindowBody) {
    int calls = 0;
    app_->show(std::make_unique<Opener>(&calls));
    app_->open_functions("A");      // windows after the opener: the loop goes on past it, as it
    app_->open_packet_editor("B");  // does after the icons of group:main (the first window)
    frames(4);   // under ASan the old range-for over `windows` was a heap-use-after-free here
    EXPECT_GE(calls, 3);
    for (const char* id : {"help", "dashboard", "A:log", "A:console", "A:calib", "A:TX", "B:RX"})
        EXPECT_NE(app_->find(id), nullptr) << id;
    int helps = 0;
    for (const auto& w : app_->windows) helps += w->id == "help";
    EXPECT_EQ(helps, 1);
}

TEST_F(Headless, ClosingAndReopeningInOneFrame) {
    app_->open_help("index");
    frames(2);
    afeui::Window* h = app_->find("help");
    ASSERT_NE(h, nullptr);
    h->open = false;      // the close box
    app_->open_help("index");   // reopened before the frame removes closed windows
    frames(2);
    ASSERT_NE(app_->find("help"), nullptr);
    EXPECT_TRUE(app_->find("help")->open);
}

TEST_F(Headless, CtrlF4ClosesTheActiveWindow) {
    app_->open_log("A");
    frames(3);
    app_->open_help("index");
    frames(3);
    press(ImGuiMod_Shift, ImGuiKey_F4);              // tile, not close
    EXPECT_NE(app_->find("help"), nullptr);
    press(ImGuiMod_Ctrl, ImGuiKey_F4);               // one press closes one window
    EXPECT_EQ(app_->find("help"), nullptr);
    ASSERT_NE(app_->find("A:log"), nullptr);
    press(ImGuiMod_Ctrl, ImGuiKey_F4);               // the next window has become active
    EXPECT_EQ(app_->find("A:log"), nullptr);
    for (int i = 0; i < 3; ++i) press(ImGuiMod_Ctrl, ImGuiKey_F4);   // the groups are only minimised
    for (const char* id : {"group:main", "group:procedures"}) {
        ASSERT_NE(app_->find(id), nullptr);
        EXPECT_TRUE(app_->find(id)->open) << id;
        EXPECT_TRUE(app_->find(id)->st.minimized) << id;
    }
}

TEST_F(Headless, CtrlF4NotBehindADialog) {
    app_->open_help("index");
    frames(3);
    app_->message("t", "text", afeui::skin::DlgIcon::Info);
    frames(3);
    press(ImGuiMod_Ctrl, ImGuiKey_F4);
    EXPECT_NE(app_->find("help"), nullptr);
}

TEST_F(Headless, ShiftF4TilesShiftF5Cascades) {
    app_->open_help("index");
    frames(3);
    afeui::Window* h = app_->find("help");
    ASSERT_NE(h, nullptr);
    h->st.maximized = true;
    press(ImGuiMod_Shift, ImGuiKey_F4);
    EXPECT_FALSE(h->st.maximized);
    h->st.maximized = true;
    press(ImGuiMod_Shift, ImGuiKey_F5);
    EXPECT_FALSE(h->st.maximized);
}

TEST_F(Headless, ActionLogRecordsWindowsAndJobs) {
    fs::path p = fs::temp_directory_path() / "afeui_actions_test.log";
    fs::remove(p);
    ASSERT_TRUE(afeui::actionlog::start(p.string()));
    afeui::Connection c;
    c.kind = afeui::Connection::Kind::Emulator;
    app_->connect(0, c);
    frames(3);
    app_->board("A").post("identify-test", [](afeui::BoardCtx&) {});
    app_->open_help("index");
    frames(3);
    app_->find("help")->open = false;
    frames(2);
    afeui::actionlog::write("test", "marker");
    afeui::actionlog::stop();
    std::ifstream f(p);
    std::stringstream ss;
    ss << f.rdbuf();
    std::string s = ss.str();
    EXPECT_NE(s.find("open  help"), std::string::npos) << s;
    EXPECT_NE(s.find("close  help"), std::string::npos) << s;
    EXPECT_NE(s.find("test  marker"), std::string::npos) << s;
    EXPECT_NE(s.find("link  A: connecting"), std::string::npos) << s;
    EXPECT_NE(s.find("job  A: identify-test"), std::string::npos) << s;
    EXPECT_NE(s.find("job end  A: identify-test"), std::string::npos) << s;
    EXPECT_FALSE(afeui::actionlog::enabled());
    fs::remove(p);
}
