// test_report.cpp - HTML reports (Q3, S6 acceptance: "complete report of one board in
// both languages"): a board_bringup run and a Y9 two-board report on emulated boards,
// rendered in English and Russian with no text left untranslated.
#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <regex>
#include <sstream>

#include "afe/bench.hpp"
#include "afe/lang.hpp"
#include "afe/procedure.hpp"
#include "afe/report.hpp"

using afe::Json;
namespace fs = std::filesystem;

namespace {

fs::path tmpdir(const char* name) {
    fs::path p = fs::temp_directory_path() / ("afecore_test_" + std::string(name));
    fs::remove_all(p);
    fs::create_directories(p);
    return p;
}

std::string slurp(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

std::string join(const std::vector<std::string>& v) {
    std::string o;
    for (const auto& s : v) o += "\n  " + s;
    return o;
}

// no placeholder left over, no English fallback, nothing unknown
void expect_complete(const afe::Lang& L, const std::string& html) {
    EXPECT_TRUE(L.missing().empty()) << L.code << " missing:" << join(L.missing());
    EXPECT_TRUE(L.fallbacks().empty()) << L.code << " English fallbacks:" << join(L.fallbacks());
    EXPECT_FALSE(std::regex_search(html, std::regex(R"(\{[0-9](:[^}]*)?\})"))) << L.code << ": a placeholder is left";
    EXPECT_NE(html.find("</html>"), std::string::npos);
}

class Report : public ::testing::Test {
protected:
    // one board_bringup run of an emulated board, shared by the tests
    static void SetUpTestSuite() {
        dir_ = tmpdir("report");
        afe::emu::AioBoard board(0);
        afe::EmulatorTransport et(board);
        afe::Link link(et);
        afe::EmulatorOperator op({{"A", &board}});
        afe::Session s(link, op, "AIO-7", "A", dir_.string());
        afe::ProcedureRunner pr(s);
        afe::Run run = pr.run("board_bringup");
        run_path_ = run.path;
        verdict_ = run.verdict();
    }
    static void TearDownTestSuite() { fs::remove_all(dir_); }
    static fs::path dir_;
    static std::string run_path_, verdict_;
};
fs::path Report::dir_;
std::string Report::run_path_, Report::verdict_;

TEST_F(Report, BoardRunEnglishAndRussian) {
    ASSERT_FALSE(run_path_.empty());
    Json run = Json::load(run_path_);
    std::size_t steps = run["order"].size();
    ASSERT_GT(steps, 10u);
    for (const char* code : {"en", "ru"}) {
        afe::Lang L = afe::Lang::load(code);
        std::string out = afe::report::write(run_path_, "", L);
        EXPECT_EQ(fs::path(out).filename().string(), fs::path(run_path_).stem().string() + "." + code + ".html");
        std::string h = slurp(out);
        expect_complete(L, h);
        // every step has its section, the run has plots
        for (std::size_t i = 1; i <= steps; ++i) EXPECT_NE(h.find("id=\"s" + std::to_string(i) + "\""), std::string::npos) << i;
        EXPECT_NE(h.find("<svg"), std::string::npos);
        EXPECT_NE(h.find("AIO-7"), std::string::npos);
        EXPECT_NE(h.find(L.tr("verdict." + verdict_)), std::string::npos);
    }
    afe::Lang ru = afe::Lang::load("ru");
    std::string h = afe::report::run_html(run, ru);
    EXPECT_NE(h.find("<html lang=\"ru\">"), std::string::npos);
    EXPECT_EQ(h.find(">pass<"), std::string::npos);   // verdicts translated
    EXPECT_NE(h.find(ru.tx(run["title"].as_string())), std::string::npos);
}

TEST_F(Report, PseudoLanguageAndResult) {
    afe::Lang q = afe::Lang::load("qps");
    std::string h = afe::report::run_html(Json::load(run_path_), q);
    EXPECT_NE(h.find("[\xc3"), std::string::npos);   // accented pseudo texts
    // one result file of the run on its own
    std::string res;
    for (const auto& f : fs::directory_iterator(dir_))
        if (f.path().extension() == ".json" && Json::load(f.path().string()).find("func")) res = f.path().string();
    ASSERT_FALSE(res.empty());
    afe::Lang ru = afe::Lang::load("ru");
    std::string r = slurp(afe::report::write(res, (dir_ / "one.html").string(), ru));
    expect_complete(ru, r);
    EXPECT_THROW(afe::report::html(Json::parse(R"({"kind": "other"})"), ru), std::invalid_argument);
}

TEST(ReportY9, TwoBoardsBothLanguages) {
    auto dir = tmpdir("report_y9");
    afe::EmulatedBench eb({}, {}, {}, dir.string());
    eb.bench.cable["name"] = "USB-C 1 m";
    eb.bench.cable["length_m"] = 1.0;
    auto runs = afe::cable::run_all(eb.bench, {"Y1", "Y2", "Y3", "Y4", "Y5", "Y6", "Y7"}, {"A", "B"},
                                    afe::kw({{"Y4", afe::kw({{"dwell", 0.02}})}}));
    auto [path, text] = afe::cable::report(eb.bench, runs, dir.string());
    ASSERT_TRUE(fs::exists(path)) << text;
    for (const char* code : {"en", "ru"}) {
        afe::Lang L = afe::Lang::load(code);
        std::string h = slurp(afe::report::write(path, "", L));
        expect_complete(L, h);
        EXPECT_NE(h.find("A-&gt;B"), std::string::npos);
        EXPECT_NE(h.find("B-&gt;A"), std::string::npos);
        EXPECT_NE(h.find("EMU-A"), std::string::npos);
        EXPECT_NE(h.find("<svg"), std::string::npos);   // plots from the result files
    }
    fs::remove_all(dir);
}

TEST(ReportSvg, AxesAndSeries) {
    Json rows = Json::parse("[[0, 1.5, 3], [1, 2.5, 2], [2, 3.5, 1]]");
    afe::Lang ru = afe::Lang::load("ru");
    std::string s = afe::report::svg_plot({"code", "mV", "n"}, rows, 0, {1, 2}, ru);
    EXPECT_NE(s.find("<svg"), std::string::npos);
    EXPECT_EQ(std::count(s.begin(), s.end(), '\n') > 5, true);
    EXPECT_NE(s.find("<polyline"), std::string::npos);
    EXPECT_NE(s.find(">2,5<"), std::string::npos);   // a tick with the decimal comma
    EXPECT_EQ(afe::report::svg_plot({"x", "y"}, Json::parse("[[\"a\", \"b\"]]"), 0, {1}, ru), "");
}

}  // namespace
