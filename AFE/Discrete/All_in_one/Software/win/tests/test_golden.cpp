// test_golden.cpp - parity with the Python prototype (SOFTWARE_PLAN.md 8):
//   Replay:   the golden ops against the recorded transcript -> same bytes, same results
//   Emulator: the golden ops against the C++ emulator -> the same transcript, byte for byte
#include <gtest/gtest.h>

#include <filesystem>

#include "afe/emulator.hpp"
#include "afe/bench.hpp"
#include "afe/procedure.hpp"
#include "afe/session.hpp"
#include "afe/transport.hpp"
#include "golden_runner.hpp"

using afe::Json;

namespace {

class Golden : public ::testing::TestWithParam<std::string> {
protected:
    Json g = Json::load(GetParam());
};

std::string name_of(const ::testing::TestParamInfo<std::string>& i) {
    return std::filesystem::path(i.param).stem().string();
}

bool is_session(const Json& g) { return g.get_string("kind", "") == "session"; }

TEST_P(Golden, ReplaySameBytesSameResults) {
    afe::ReplayTransport rp(g["transcript"]);
    afe::Link link(rp);
    afe::ReplayOperator op(rp.operator_answers());
    afe::Session s(link, op, "EMU", "A", "", std::string());
    golden::Runner run(link, nullptr, is_session(g) ? &s : nullptr);
    std::size_t k = 0;
    const auto& ops = g["ops"].as_array();
    for (std::size_t i = 0; i < ops.size(); ++i) {
        const std::string& kind = ops[i][0].as_string();
        if (kind == "switch" || kind == "fault") continue;
        Json got = run.op(ops[i]);
        std::string d = golden::diff(got, g["results"][i]);
        EXPECT_EQ(d, "") << "op " << i << " " << ops[i].dump();
        ++k;
    }
    EXPECT_TRUE(rp.done()) << "transcript not used up: " << rp.position();
    EXPECT_TRUE(op.done()) << "operator answers not used up";
    EXPECT_GT(k, 0u);
}

TEST_P(Golden, EmulatorSameTranscript) {
    afe::emu::BoardParams p;
    p.seed = static_cast<std::uint64_t>(g["board"].get_int("seed", 1));
    afe::emu::AioBoard board(static_cast<int>(g["sw"].as_int()), p);
    afe::EmulatorTransport et(board);
    afe::RecordingTransport rec(et);
    afe::Link link(rec);
    afe::EmulatorOperator eop({{"A", &board}});
    afe::RecordingOperator op(eop, rec);
    afe::Session s(link, op, "EMU", "A", "", std::string());
    golden::Runner run(link, &board, is_session(g) ? &s : nullptr);
    Json results = run.run(g["ops"]);
    const auto& want = g["transcript"]["events"].as_array();
    const auto& got = rec.events().as_array();
    std::size_t n = std::min(want.size(), got.size());
    for (std::size_t i = 0; i < n; ++i) {
        std::string d = golden::diff(got[i], want[i], "event", 0.0);
        ASSERT_EQ(d, "") << "event " << i << ": " << got[i].dump() << " vs " << want[i].dump();
    }
    EXPECT_EQ(got.size(), want.size());
    EXPECT_EQ(golden::diff(results, g["results"]), "");
}

// ---------------------------------------------------------------- two boards (kind "bench")
Json bench_op(afe::Bench& b, const Json& o) {
    const std::string& k = o[0].as_string();
    if (k == "cable") {
        auto r = afe::cable::tests().at(o[1].as_string()).fn(b, o.size() > 2 ? o[2] : Json::object());
        return golden::strip_times(r->to_dict());
    }
    if (k == "all_idle") {
        b.all_idle();
        return Json();
    }
    if (k == "events") {
        Json a = Json::array();
        for (const auto& e : b.events) a.push_back(Json(Json::Array{afe::py_round(e.t, 9), e.role, e.action}));
        return a;
    }
    if (k == "cable_info") return b.cable;
    if (k == "cal") return b[o[1].as_string()].cal.as_dict();
    throw std::invalid_argument("unknown op " + k);
}

Json bench_run(afe::Bench& b, const Json& ops) {
    Json out = Json::array();
    for (const auto& o : ops.as_array()) {
        try {
            out.push_back(bench_op(b, o));
        } catch (const std::exception& e) {
            Json x = Json::object();
            x["error"] = afe::py_error_name(e);
            out.push_back(x);
        }
    }
    return out;
}

class GoldenBench : public ::testing::TestWithParam<std::string> {
protected:
    Json g = Json::load(GetParam());
};

TEST_P(GoldenBench, ReplaySameBytesSameResults) {
    auto clock = std::make_shared<afe::VirtualClock>();
    afe::ReplayTransport pa(g["transcript"]["A"], clock), pb(g["transcript"]["B"], clock);
    afe::Link la(pa), lb(pb);
    afe::ReplayOperator op(pa.operator_answers());
    afe::Session sa(la, op, "EMU-A", "A", "", std::string()), sb(lb, op, "EMU-B", "A", "", std::string());
    afe::Bench bench(sa, sb, afe::kw({{"name", "USB-C 1 m"}, {"length_m", 1.0}, {"loss_db", Json()}}));
    Json res = bench_run(bench, g["ops"]);
    for (std::size_t i = 0; i < res.size(); ++i)
        EXPECT_EQ(golden::diff(res[i], g["results"][i]), "") << "op " << i << " " << g["ops"][i].dump();
    EXPECT_TRUE(pa.done()) << "A transcript not used up: " << pa.position();
    EXPECT_TRUE(pb.done()) << "B transcript not used up: " << pb.position();
    EXPECT_TRUE(op.done());
}

TEST_P(GoldenBench, EmulatorSameTranscripts) {
    auto clock = std::make_shared<afe::VirtualClock>();
    afe::emu::AioBoard a(0, afe::EmulatedBench::default_a(), "A"), b(0, afe::EmulatedBench::default_b(), "B");
    auto line = afe::emu::connect(a, b, afe::emu::Cable{});
    afe::EmulatorTransport ea(a, 921600.0, 0.0, clock), eb(b, 921600.0, 0.0, clock);
    afe::RecordingTransport ra(ea), rb(eb);
    afe::Link la(ra), lb(rb);
    afe::EmulatorOperator eop({{"A", &a}, {"B", &b}});
    afe::RecordingOperator op(eop, ra);
    afe::Session sa(la, op, "EMU-A", "A", "", std::string()), sb(lb, op, "EMU-B", "A", "", std::string());
    afe::Bench bench(sa, sb, afe::kw({{"name", "USB-C 1 m"}, {"length_m", 1.0}, {"loss_db", Json()}}));
    Json res = bench_run(bench, g["ops"]);
    for (const char* role : {"A", "B"}) {
        const auto& want = g["transcript"][role]["events"].as_array();
        const auto& got = (std::string(role) == "A" ? ra : rb).events().as_array();
        std::size_t n = std::min(want.size(), got.size());
        for (std::size_t i = 0; i < n; ++i)
            ASSERT_EQ(golden::diff(got[i], want[i], "event", 0.0), "")
                << role << " event " << i << ": " << got[i].dump() << " vs " << want[i].dump();
        EXPECT_EQ(got.size(), want.size()) << role;
    }
    EXPECT_EQ(golden::diff(res, g["results"]), "");
}

std::vector<std::string> files_of(bool bench) {
    std::vector<std::string> out;
    for (const auto& f : golden::golden_files())
        if ((Json::load(f).get_string("kind", "") == "bench") == bench) out.push_back(f);
    return out;
}

INSTANTIATE_TEST_SUITE_P(Files, GoldenBench, ::testing::ValuesIn(files_of(true)), name_of);

INSTANTIATE_TEST_SUITE_P(Files, Golden, ::testing::ValuesIn(files_of(false)), name_of);

}  // namespace
