// test_functions.cpp - the session layer outside the golden data: limits, keyword
// arguments, procedure loading, calibration DB, board map, profiles and the Y9 report.
#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>

#include "afe/bench.hpp"
#include "afe/functions.hpp"
#include "afe/procedure.hpp"

using afe::Json;
namespace fs = std::filesystem;

namespace {

fs::path tmpdir(const char* name) {
    fs::path p = fs::temp_directory_path() / ("afecore_test_" + std::string(name));
    fs::remove_all(p);
    fs::create_directories(p);
    return p;
}

TEST(Limits, LoadVerdictWindow) {
    auto L = afe::Limits::load();
    EXPECT_GT(L.size(), 50u);
    const auto& v480 = L.at("pll.vco.v480");
    EXPECT_EQ(v480.verdict(3.0), afe::PASS);
    EXPECT_EQ(v480.verdict(std::nullopt), afe::FAIL);
    EXPECT_EQ(v480.verdict(100.0), afe::FAIL);
    EXPECT_EQ(L.at("usb.hs.vhssq").window(), "100 .. 150 mV");
    EXPECT_THROW(L.at("no.such"), std::out_of_range);
    Json bad = Json::parse(R"({"version": 1, "limits": {"a.b": {"desc": "x", "unit": "V", "kind": "limit",
                                                                  "src": "s", "min": 2, "max": 1}}})");
    EXPECT_THROW(afe::Limits::from_json(bad), afe::LimitError);
    Json unk = Json::parse(R"({"version": 1, "limits": {"a.b": {"desc": "x", "unit": "V", "kind": "info",
                                                                  "src": "s", "tpy": 1}}})");
    EXPECT_THROW(afe::Limits::from_json(unk), afe::LimitError);
}

TEST(Result, JudgeVerdictSaveCsv) {
    auto L = afe::Limits::load();
    afe::Result r("P5", "VCO", std::string("PLL"), std::string("AIO-1 (A)"), Json::object(), {"v", "f", "note"}, &L);
    r.add({1.5, 480e6, "a,\"b\""});
    EXPECT_THROW(r.add({1}), std::invalid_argument);
    EXPECT_EQ(r.judge("pll.vco.v480", 3.0), afe::PASS);
    EXPECT_EQ(r.judge("pll.vco.v480", std::nullopt), afe::SKIPPED);
    EXPECT_EQ(r.verdict(), afe::PASS);
    r.judge("pll.vco.v480", 9.0);
    EXPECT_EQ(r.verdict(), afe::FAIL);
    auto dir = tmpdir("result");
    std::string p = r.save(dir.string(), "x");
    Json d = Json::load(p);
    EXPECT_EQ(d["verdict"].as_string(), "fail");
    EXPECT_EQ(d["files"][0].as_string(), "x.csv");
    std::ifstream f(dir / "x.csv", std::ios::binary);
    std::string text((std::istreambuf_iterator<char>(f)), {});
    EXPECT_EQ(text, "v,f,note\r\n1.5,480000000.0,\"a,\"\"b\"\"\"\r\n");
    fs::remove_all(dir);
}

TEST(Calibration, PersistsPerBoard) {
    auto dir = tmpdir("cal");
    {
        auto c = afe::Calibration::for_board(dir.string(), "AIO-7");
        c.set("rx.sq_ratio", 0.094, "X9");
        c.set("rx.sq_ratio", 0.095, "X-2");
    }
    auto c = afe::Calibration::for_board(dir.string(), "AIO-7");
    EXPECT_DOUBLE_EQ(*c.get_double("rx.sq_ratio"), 0.095);
    EXPECT_TRUE(c.get("nope").is_null());
    fs::remove_all(dir);
}

TEST(Args, DefaultsAndUnknownKeys) {
    Json a = afe::kw({{"start", 5}, {"apply", true}});
    afe::Args r(a, "f");
    EXPECT_EQ(r.i("start", 1), 5);
    EXPECT_EQ(r.i("stop", 9), 9);
    EXPECT_TRUE(r.b("apply", false));
    EXPECT_NO_THROW(r.check());
    afe::Args r2(afe::kw({{"nope", 1}}), "f");
    EXPECT_THROW(r2.check(), afe::ArgumentError);
    EXPECT_EQ(afe::py_range(0, 10, 4), (std::vector<int>{0, 4, 8}));
    EXPECT_EQ(afe::py_repr(Json::parse(R"({"A": 1, "B": "x", "C": [true, null]})")), "{'A': 1, 'B': 'x', 'C': [True, None]}");
}

TEST(Json, PythonFloatRepr) {
    for (auto [v, t] : std::vector<std::pair<double, const char*>>{{480e6, "480000000.0"}, {1e16, "1e+16"},
                                                                  {1.5e-5, "1.5e-05"}, {0.0001, "0.0001"},
                                                                  {-2.5, "-2.5"}, {0.1, "0.1"}, {123456789012345.6, "123456789012345.6"},
                                                                  {1e22, "1e+22"}, {5e-324, "5e-324"}, {0.0, "0.0"}})
        EXPECT_EQ(afe::py_float_repr(v), t);
    EXPECT_EQ(Json(480e6).dump(), "480000000.0");
}

TEST(Helpers, CrossingLinfitStats) {
    auto c = afe::fn::crossing({1, 2, 3}, {10, 20, 30}, 25);
    ASSERT_TRUE(c.x);
    EXPECT_DOUBLE_EQ(*c.x, 2.5);
    EXPECT_DOUBLE_EQ(*c.slope, 10);
    EXPECT_FALSE(afe::fn::crossing({1, 2}, {1, 2}, 5).x);
    auto [k, b] = afe::fn::linfit({0, 1, 2}, {1, 3, 5});
    EXPECT_DOUBLE_EQ(k, 2);
    EXPECT_DOUBLE_EQ(b, 1);
    Json s = afe::fn::stats({1, 2, 3});
    EXPECT_DOUBLE_EQ(s["std"].as_double(), 1.0);
    EXPECT_TRUE(afe::fn::stats({})["mean"].is_null());
}

TEST(Procedure, LoadsAllAndExpandsIncludes) {
    auto L = afe::Limits::load();
    auto ids = afe::available_procedures();
    ASSERT_EQ(ids.size(), 5u);
    for (const auto& id : ids) EXPECT_NO_THROW(afe::load_procedure(id, &L)) << id;
    Json p = afe::load_procedure("board_bringup", &L);
    const auto& steps = p["steps"].as_array();
    EXPECT_GT(steps.size(), 30u);
    EXPECT_EQ(steps.front()["id"].as_string().rfind("tx_bringup/", 0), 0u);
    EXPECT_EQ(steps.back()["id"].as_string(), "x4_pll_cdr");
    for (const auto& st : steps) {
        if (const Json* a = st.find("action")) {
            EXPECT_TRUE(afe::actions().count(a->as_string())) << a->as_string();
        }
    }
}

TEST(Procedure, RejectsBadFiles) {
    auto dir = tmpdir("proc");
    auto write = [&](const char* name, const char* text) {
        std::ofstream(dir / name) << text;
        return (dir / name).string();
    };
    EXPECT_THROW(afe::load_procedure(write("a.json", R"({"id": "a", "title": "t", "steps": [{"id": "on", "action": "nope"}]})")),
                 afe::ProcedureError);
    EXPECT_THROW(afe::load_procedure(write("b.json", R"({"id": "b", "title": "t", "steps": [{"id": "Bad"}]})")),
                 afe::ProcedureError);
    EXPECT_THROW(afe::load_procedure(write("c.json", R"({"id": "c", "title": "t", "steps": [{"id": "x"}, {"id": "x"}]})")),
                 afe::ProcedureError);
    EXPECT_THROW(afe::load_procedure(write("d.json", R"({"id": "d", "title": "t", "extra": 1})")), afe::ProcedureError);
    fs::remove_all(dir);
}

TEST(Procedure, RunSavesAndResumes) {
    auto dir = tmpdir("run");
    afe::emu::AioBoard board(2);
    afe::EmulatorTransport et(board);
    afe::Link link(et);
    afe::EmulatorOperator op({{"A", &board}});
    afe::Session s(link, op, "EMU", "A", dir.string());
    afe::ProcedureRunner pr(s);
    afe::Run run = pr.run("pll_bringup");
    EXPECT_EQ(run.verdict(), afe::PASS) << run.summary();
    ASSERT_FALSE(run.path.empty());
    EXPECT_TRUE(fs::exists(run.path));
    std::size_t n = s.results.size();
    afe::Run again = pr.run("pll_bringup", run.path);   // every step passed: nothing repeated
    EXPECT_EQ(s.results.size(), n);
    EXPECT_EQ(again.verdict(), afe::PASS);
    fs::remove_all(dir);
}

TEST(General, ProfileRoundTripAndResetCheck) {
    afe::emu::AioBoard board(3);
    afe::EmulatorTransport et(board);
    afe::Link link(et);
    afe::EmulatorOperator op({{"A", &board}});
    afe::Session s(link, op, "EMU", "A", "", std::string());
    EXPECT_TRUE(afe::reset_check(s)["CDR"].as_array().empty());
    Json prof = afe::save_profile(s, {"CDR"});
    s.cdr().set_va(1234);
    Json d = afe::diff_profile(s, prof);
    ASSERT_EQ(d["CDR"].as_array().size(), 1u);
    EXPECT_EQ(d["CDR"][0][0].as_string(), "DACA");
    afe::apply_profile(s, prof);
    EXPECT_TRUE(afe::diff_profile(s, prof)["CDR"].as_array().empty());
    EXPECT_TRUE(afe::integrity_check(s)["CDR"].as_array().empty());
}

TEST(Functions, CdrExternalDataD10) {
    // the emulator has nothing at the SMA input: every point is measured, no PRBS bits
    afe::emu::AioBoard board(3);
    afe::EmulatorTransport et(board);
    afe::Link link(et);
    afe::EmulatorOperator op({{"A", &board}});
    afe::Session s(link, op, "EMU", "A", "", std::string());
    auto r = afe::fn::cdr_ext_data(s, Json::parse(R"({"points": [[0, 0], [100, 0.3]], "dwell": 0.1})"));
    ASSERT_EQ(r->rows.size(), 2u);
    EXPECT_EQ(r->columns.size(), r->rows[0].size());
    EXPECT_EQ(r->rows[1][0].as_double(), 100.0);
    EXPECT_EQ(r->rows[1][1].as_double(), 0.3);
    ASSERT_EQ(r->derived["jitter_tolerance"].size(), 2u);
    EXPECT_TRUE(r->derived["jitter_tolerance"][0][1].is_null());   // no error-free point
    EXPECT_EQ(s.cdr().field("CTRL", "DSRC_FPGA"), 1u);   // back to the FPGA pattern
    std::size_t confirms = 0;
    for (const auto& e : op.log) confirms += e.kind == "confirm";
    EXPECT_EQ(confirms, 2u);
    // the operator skips a point
    afe::ScriptOperator sk({}, false);
    afe::Session s2(link, sk, "EMU", "A", "", std::string());
    auto r2 = afe::fn::cdr_ext_data(s2, Json::parse(R"({"points": [[0, 0]], "dwell": 0.1})"));
    EXPECT_TRUE(r2->rows.empty());
    EXPECT_FALSE(r2->notes.empty());
    EXPECT_THROW(afe::fn::cdr_ext_data(s, Json::parse(R"({"points": [[0]]})")), afe::ArgumentError);
    EXPECT_THROW(afe::fn::cdr_ext_data(s, Json::parse(R"({"pts": []})")), afe::ArgumentError);
}

TEST(Bench, BoardMapResolve) {
    afe::BoardMap m;
    m.roles = Json::parse(R"({"A": {"port": "COM7", "location": "L1"}, "B": {"port": "COM9", "location": "L2"}})");
    std::vector<afe::PortInfo> ports(2);
    ports[0].device = "COM8";
    ports[0].location = "L1";
    ports[1].device = "COM9";
    ports[1].location = "L3";
    auto [roles, warn] = m.resolve(ports);
    EXPECT_EQ(roles["A"], "COM8");
    EXPECT_EQ(roles["B"], "COM9");
    ASSERT_EQ(warn.size(), 2u);
    EXPECT_NE(warn[0].find("is now COM8"), std::string::npos);
    EXPECT_NE(warn[1].find("adapter moved"), std::string::npos);
}

TEST(Bench, InterlockAndRunAllReport) {
    auto dir = tmpdir("bench");
    afe::EmulatedBench eb({}, {}, {}, dir.string());
    eb.bench["A"].tx().set("CTRL", {{"DRV_DIS", 0}});
    eb.bench["A"].tx().start("TEST_PACKET", "HS", true);   // B's state unknown: idled first
    eb.bench["B"].tx().set("CTRL", {{"DRV_DIS", 0}});
    eb.bench["B"].tx().start("TEST_PACKET", "HS", true);   // A drives: idled first
    EXPECT_FALSE(eb.bench.tx_may_drive("A"));
    EXPECT_TRUE(eb.line->collisions.empty());
    ASSERT_FALSE(eb.bench.events.empty());
    EXPECT_EQ(eb.bench.events.back().action, "idled TX of A");
    auto runs = afe::cable::run_all(eb.bench, {"Y4", "Y5"}, {"A", "B"}, afe::kw({{"Y4", afe::kw({{"dwell", 0.02}})}}));
    ASSERT_EQ(runs.size(), 4u);
    auto [path, text] = afe::cable::report(eb.bench, runs, dir.string());
    EXPECT_TRUE(fs::exists(path));
    EXPECT_NE(text.find("Two-board report: A = EMU-A, B = EMU-B"), std::string::npos) << text;
    EXPECT_EQ(Json::load(path)["verdict"].as_string(), "pass") << text;
    for (const auto& r : runs) EXPECT_TRUE(r.result->path && fs::exists(*r.result->path));
    fs::remove_all(dir);
}

}  // namespace
