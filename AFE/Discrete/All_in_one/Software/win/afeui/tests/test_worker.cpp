// test_worker.cpp - the board worker in threaded mode (as afebench.exe runs it; the shot
// scenes use the synchronous mode): connect an emulated board, polling, user jobs in order,
// errors reported in the snapshot, cancel of a waiting job, disconnect, clean shutdown.
#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <functional>
#include <thread>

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
