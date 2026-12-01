// test_worker.cpp - the board worker in threaded mode (as afebench.exe runs it; the shot
// scenes use the synchronous mode): connect an emulated board, polling, user jobs in order,
// errors reported in the snapshot, cancel of a waiting job, disconnect, clean shutdown;
// the debug action log written from the worker threads.
#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <functional>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <thread>

#include "app/actionlog.hpp"
#include "app/board.hpp"

using afeui::BoardCtx;
using afeui::BoardWorker;
using afeui::Connection;

namespace {

bool wait_for(const std::function<bool()>& cond, double seconds = 10) {
    auto end = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);
    while (std::chrono::steady_clock::now() < end) {
        if (cond()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return cond();
}

Connection emulator(int seed) {
    Connection c;
    c.kind = Connection::Kind::Emulator;
    c.seed = seed;
    return c;
}

}  // namespace

TEST(ThreadedWorker, ConnectPollJobsDisconnect) {
    BoardWorker w("A", true);
    w.poll_interval = 0.02;
    w.connect(emulator(3));
    ASSERT_TRUE(wait_for([&] { return w.snapshot().connected(); })) << w.snapshot().error;
    // the poll reads the ID: the selected block is known, its registers are shadowed
    ASSERT_TRUE(wait_for([&] { auto s = w.snapshot(); return !s.block.empty() && s.reg(s.block, "STATUS").has_value(); }));
    EXPECT_TRUE(w.snapshot().link_check.has_value());   // C7 on connect
    EXPECT_GT(w.log_size(), 0u);

    // user jobs run in order on the worker thread
    std::atomic<int> seq{0};
    int first = -1, second = -1;
    w.post("one", [&](BoardCtx& c) { first = seq++; c.link->read_id(); });
    w.post("two", [&](BoardCtx&) { second = seq++; });
    ASSERT_TRUE(wait_for([&] { return seq.load() == 2 && w.idle(); }));
    EXPECT_EQ(first, 0);
    EXPECT_EQ(second, 1);

    // an exception in a job: reported, the worker carries on
    int err0 = w.snapshot().error_id;
    w.post("boom", [](BoardCtx&) { throw std::runtime_error("expected failure"); });
    ASSERT_TRUE(wait_for([&] { return w.snapshot().error_id > err0; }));
    EXPECT_NE(w.snapshot().error.find("expected failure"), std::string::npos);
    std::atomic<bool> after{false};
    w.post("after", [&](BoardCtx&) { after = true; });
    ASSERT_TRUE(wait_for([&] { return after.load(); }));

    // cancel: a job waiting on the board clock stops at its next wait
    std::atomic<bool> started{false};
    w.post("wait", [&](BoardCtx& c) {
        started = true;
        for (;;) c.link->clock().sleep(0.01);   // virtual clock: only cancel ends it
    });
    ASSERT_TRUE(wait_for([&] { return started.load(); }));
    w.cancel();
    ASSERT_TRUE(wait_for([&] { return w.idle(); }));
    EXPECT_NE(w.snapshot().error.find("cancelled"), std::string::npos);

    w.disconnect();
    ASSERT_TRUE(wait_for([&] { return !w.snapshot().connected(); }));
}

TEST(ThreadedWorker, DestroyWhileBusy) {
    // the destructor stops a running job and joins the thread (closing the app mid-test)
    auto w = std::make_unique<BoardWorker>("B", true);
    w->connect(emulator(5));
    ASSERT_TRUE(wait_for([&] { return w->snapshot().connected(); }));
    std::atomic<bool> started{false};
    w->post("long", [&](BoardCtx& c) {
        started = true;
        for (;;) c.link->clock().sleep(0.01);
    });
    ASSERT_TRUE(wait_for([&] { return started.load(); }));
    w.reset();
    SUCCEED();
}

// the debug action log written from two board threads and this (UI) thread at once
// (ThreadSanitizer: no race on the file, the frame number or the window context)
TEST(ThreadedWorker, ActionLogFromWorkerThreads) {
    namespace fs = std::filesystem;
    fs::path p = fs::temp_directory_path() / "afeui_actions_threads.log";
    fs::remove(p);
    ASSERT_TRUE(afeui::actionlog::start(p.string()));
    {
        BoardWorker a("A", true), b("B", true);
        a.poll_interval = b.poll_interval = 0.01;
        a.connect(emulator(1));
        b.connect(emulator(2));
        ASSERT_TRUE(wait_for([&] { return a.snapshot().connected() && b.snapshot().connected(); }));
        std::atomic<int> done{0};
        for (int i = 0; i < 20; ++i) {
            a.post("job a", [&](BoardCtx& c) { c.link->read_id(); ++done; });
            b.post("job b", [&](BoardCtx& c) { c.link->read_id(); ++done; });
            afeui::actionlog::set_frame(i);
            afeui::actionlog::set_context(i % 2 ? "A:TX" : "");
            afeui::actionlog::write("button", "x");
        }
        ASSERT_TRUE(wait_for([&] { return done.load() == 40; }));
        afeui::actionlog::set_context("");
    }
    afeui::actionlog::stop();
    std::ifstream f(p);
    std::stringstream ss;
    ss << f.rdbuf();
    std::string s = ss.str();
    auto count = [&](const std::string& what) {
        std::size_t n = 0;
        for (std::size_t q = s.find(what); q != std::string::npos; q = s.find(what, q + 1)) ++n;
        return n;
    };
    EXPECT_EQ(count("job end  A: job a"), 20u);   // (connecting posts its own jobs too)
    EXPECT_EQ(count("job end  B: job b"), 20u);
    EXPECT_NE(s.find("button  x  [A:TX]"), std::string::npos);
    EXPECT_EQ(s.find("job end  A: job a  ["), std::string::npos);   // no window context on a worker line
    fs::remove(p);
}
