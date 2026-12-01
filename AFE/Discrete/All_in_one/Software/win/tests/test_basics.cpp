// test_basics.cpp - JSON, USB helpers, Python rounding, record / replay transports
#include <gtest/gtest.h>

#include <utility>

#include "afe/blocks.hpp"
#include "afe/json.hpp"
#include "afe/transport.hpp"
#include "afe/usb.hpp"

using namespace afe;

TEST(Json, RoundTripKeepsOrderAndIntegers) {
    Json j = Json::parse(R"({"b": 1, "a": [1.5, "x\n", null, true, -7], "big": 4294967295, "u": "é"})");
    EXPECT_EQ(j.as_object()[0].first, "b");
    EXPECT_TRUE(j["big"].is_int());
    EXPECT_EQ(j["big"].as_int(), 4294967295LL);
    EXPECT_EQ(j["a"][1].as_string(), "x\n");
    EXPECT_EQ(j["u"].as_string(), "\xc3\xa9");
    EXPECT_EQ(Json::parse(j.dump()), j);
    EXPECT_EQ(Json::parse(j.dump(1)), j);
    EXPECT_EQ(Json(0.1).dump(), "0.1");
    EXPECT_EQ(Json(2.0).dump(), "2.0");
    EXPECT_THROW(Json::parse("{\"a\": }"), JsonError);
    EXPECT_THROW(std::as_const(j)["missing"], JsonError);
}

TEST(Json, CopiesAreIndependent) {
    Json a = Json::object();
    a["x"] = 1;
    Json b = a;
    b["x"] = 2;
    EXPECT_EQ(a["x"].as_int(), 1);
}

TEST(PyRound, HalfToEven) {
    EXPECT_EQ(py_round(2.5), 2.0);
    EXPECT_EQ(py_round(3.5), 4.0);
    EXPECT_EQ(py_round(-0.5), -0.0);
    EXPECT_DOUBLE_EQ(py_round(2.675, 2), 2.67);   // binary below the tie
    EXPECT_DOUBLE_EQ(py_round(0.125, 2), 0.12);   // exact tie: even
    EXPECT_DOUBLE_EQ(py_round(1234.56789, 1), 1234.6);
}

TEST(Usb, CrcAndTemplates) {
    EXPECT_EQ(usb::sof(0x123), (usb::Bytes{0xA5, 0x23, 0xF1}));     // usb.py: a5 23 f1
    EXPECT_EQ(usb::check(usb::test_packet()), "CRC16 ok");
    EXPECT_EQ(usb::test_packet().size(), 56u);
    EXPECT_EQ(usb::check(*usb::templ("SETUP")), "CRC5 ok");
    EXPECT_EQ(usb::check(*usb::templ("ACK")), "ok");
    auto d = usb::data("DATA1", {1, 2, 3});
    EXPECT_EQ(usb::check(d), "CRC16 ok");
    d[2] ^= 1;
    EXPECT_EQ(usb::check(d), "CRC16 error");
    EXPECT_EQ(usb::check({0xC4}), "PID error");
    EXPECT_EQ(usb::prbs7_tx(4), (usb::Bytes{0x7F, 0x20, 0x18, 0x8A}));
}

TEST(Usb, LineBits) {
    auto b = usb::line_bits({0xFF}, true, true);
    // SYNC 32 + 8 data + 1 stuffed + 8 EOP
    EXPECT_EQ(b.size(), 32u + 9u + 8u);
    EXPECT_EQ(usb::line_bits({0x00}, false, false).size(), 8u);
}

namespace {
// echoes R addr -> addr + 1, ignores everything else
class Echo : public ByteDevice {
public:
    Reply rx_byte(std::uint8_t b, double t) override {
        if (st_ == 0) {
            st_ = b == 0x52 ? 1 : 0;
            return {};
        }
        st_ = 0;
        return {{t + 10.0 / 921600, static_cast<std::uint8_t>(b + 1)}};
    }
    void advance(double) override {}

private:
    int st_ = 0;
};
}  // namespace

TEST(Transport, EmulatorTimingAndRecordReplay) {
    Echo dev;
    EmulatorTransport t(dev);
    RecordingTransport rec(t);
    rec.write({0x52, 0x10});
    EXPECT_EQ(rec.read(1, 0.1), (Bytes{0x11}));
    EXPECT_NEAR(t.clock().now(), 3 * byte_time(921600), 1e-12);
    rec.clock().sleep(0.5);
    rec.write({0x52, 0x20});
    EXPECT_EQ(rec.read(2, 0.01), (Bytes{0x21}));   // short read: waits for the timeout
    rec.flush_input();
    Json tr = Json::parse(rec.transcript().dump());
    ReplayTransport rp(tr);
    rp.write({0x52, 0x10});
    EXPECT_EQ(rp.read(1, 0.1), (Bytes{0x11}));
    EXPECT_NEAR(rp.clock().now(), 3 * byte_time(921600), 1e-12);   // time follows the transcript
    rp.clock().sleep(0.5);
    EXPECT_THROW(rp.write({0x52, 0x21}), ReplayMismatch);
}

#include "afe/pyrandom.hpp"

TEST(PyRandom, MatchesCPython) {
    // values printed by CPython 3.12: random.Random(7) ...
    PyRandom r(7);
    EXPECT_EQ(r.random(), 0.32383276483316237);
    EXPECT_EQ(r.random(), 0.15084917392450192);
    EXPECT_EQ(r.random(), 0.6509344730398537);
    EXPECT_EQ(r.gauss(0, 1), 1.112914852545535);
    EXPECT_EQ(r.gauss(0, 1), 0.5446590190449835);
    EXPECT_EQ(r.gauss(0, 1), -0.22972548234202542);
    EXPECT_EQ(r.randrange(256), 109u);
    std::vector<int> v(13);
    for (int i = 0; i < 13; ++i) v[static_cast<std::size_t>(i)] = i;
    EXPECT_EQ(r.choice(v), 0);
    EXPECT_EQ(r.getrandbits(40), 477110510426u);
    PyRandom big((1ULL << 40) + 5);
    EXPECT_EQ(big.random(), 0.5043802970418443);
    PyRandom one(1);
    EXPECT_EQ(one.gauss(0.0, 0.06), 0.07729108518932777);
}
