// actionlog.cpp - see actionlog.hpp
#include "app/actionlog.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <thread>
#include <vector>

namespace fs = std::filesystem;

namespace afeui::actionlog {

namespace {

std::mutex g_m;
std::ofstream g_f;
std::string g_path;
std::atomic<bool> g_on{false};
std::string g_ctx;                 // UI thread only
std::atomic<int> g_frame{-1};
std::atomic<std::thread::id> g_ui{};   // the thread that runs the frames

std::tm local(std::time_t t) {
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &t);
#else
    localtime_r(&t, &tm);
#endif
    return tm;
}

std::string stamp() {
    auto now = std::chrono::system_clock::now();
    std::tm tm = local(std::chrono::system_clock::to_time_t(now));
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count() % 1000;
    char b[32];
    std::snprintf(b, sizeof b, "%02d:%02d:%02d.%03d", tm.tm_hour, tm.tm_min, tm.tm_sec, static_cast<int>(ms));
    return b;
}

// one line: control characters (a multi-line message) become spaces
std::string flat(std::string s) {
    for (auto& c : s)
        if (static_cast<unsigned char>(c) < 0x20) c = ' ';
    return s;
}

}  // namespace

bool start(const std::string& path) {
    stop();
    std::error_code ec;
    fs::path p(path);
    if (p.has_parent_path()) fs::create_directories(p.parent_path(), ec);
    std::lock_guard<std::mutex> lk(g_m);
    g_f.open(p, std::ios::app);
    if (!g_f) return false;
    g_path = path;
    std::tm tm = local(std::time(nullptr));
    char b[64];
    std::strftime(b, sizeof b, "%Y-%m-%d %H:%M:%S", &tm);
    g_f << "# AFE Test Bench action log, started " << b << "\n" << std::flush;
    g_on = true;
    return true;
}

void stop() {
    std::lock_guard<std::mutex> lk(g_m);
    if (g_f.is_open()) {
        g_f << stamp() << "  -  log  stopped\n";
        g_f.close();
    }
    g_on = false;
    g_path.clear();
}

bool enabled() { return g_on; }

std::string path() {
    std::lock_guard<std::mutex> lk(g_m);
    return g_path;
}

void write(const std::string& kind, const std::string& text) {
    if (!g_on) return;
    bool ui = std::this_thread::get_id() == g_ui.load();   // the window context belongs to the UI thread
    std::lock_guard<std::mutex> lk(g_m);
    if (!g_f.is_open()) return;
    g_f << stamp() << "  f" << g_frame.load() << "  " << kind << "  " << flat(text);
    if (ui && !g_ctx.empty()) g_f << "  [" << g_ctx << "]";
    g_f << "\n" << std::flush;   // complete up to a crash
}

void set_context(const std::string& window_id) { g_ctx = window_id; }

void set_frame(int frame) {
    g_frame = frame;
    g_ui = std::this_thread::get_id();
}

std::string label(const char* l) {
    std::string s = l ? l : "";
    auto h = s.find("##");
    if (h != std::string::npos) {
        std::string id = s.substr(h + (s.compare(h, 3, "###") == 0 ? 3 : 2));
        s.erase(h);
        if (s.empty()) s = "#" + id;   // an icon-only / unlabelled widget: its id
    }
    return s;
}

std::string new_file(const std::string& dir, int keep) {
    std::error_code ec;
    std::vector<fs::path> old;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        const fs::path& p = it->path();
        if (p.filename().string().rfind("actions_", 0) == 0) old.push_back(p);
    }
    std::sort(old.begin(), old.end());   // the names sort by time
    for (std::size_t i = 0; i + static_cast<std::size_t>(std::max(1, keep)) <= old.size(); ++i) fs::remove(old[i], ec);
    std::tm tm = local(std::time(nullptr));
    char b[64];
    std::strftime(b, sizeof b, "actions_%Y%m%d_%H%M%S.log", &tm);
    return (fs::path(dir) / b).string();
}

}  // namespace afeui::actionlog
