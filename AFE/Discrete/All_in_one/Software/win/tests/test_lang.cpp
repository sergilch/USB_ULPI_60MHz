// test_lang.cpp - afe::Lang (S6 localization): keys, fallback, plurals, placeholders,
// decimal separator, data texts by their English text, the pseudo-language.
#include <gtest/gtest.h>

#include <algorithm>
#include <filesystem>
#include <fstream>

#include "afe/lang.hpp"

namespace fs = std::filesystem;

namespace {

// a private language directory: en.json + ru.json written by the test
class LangTest : public ::testing::Test {
protected:
    std::string dir;
    void SetUp() override {
        dir = (fs::temp_directory_path() / ("afe_lang_test_" + std::to_string(::testing::UnitTest::GetInstance()->random_seed()) + "_" +
                                            ::testing::UnitTest::GetInstance()->current_test_info()->name()))
                  .string();
        fs::create_directories(dir + "/en/help");
        fs::create_directories(dir + "/ru/help");
        std::ofstream(dir + "/en.json") << R"J({"lang": "en", "name": "English", "decimal": ".", "plural": "en", "texts": {
            "dlg.ok": "OK",
            "only.en": "English only",
            "status.reqs": "{0} req/s",
            "val": "{0} is {1:.3f} V",
            "hex": "addr {0:X}h",
            "rows": {"one": "{0} row", "other": "{0} rows"},
            "core.skipped": "{0} point(s) skipped by the operator",
            "core.differs": "differs: {0}",
            "core.lock": "lock time",
            "core.fmt.comma": "{0}, {1}"
        }})J";
        std::ofstream(dir + "/ru.json") << R"J({"lang": "ru", "name": "Русский", "decimal": ",", "plural": "ru", "texts": {
            "dlg.ok": "ОК",
            "status.reqs": "{0} запр./с",
            "val": "{1:.3f} В - это {0}",
            "hex": "адрес {0:X}h",
            "rows": {"one": "{0} строка", "few": "{0} строки", "many": "{0} строк", "other": "{0} строки"},
            "core.skipped": "пропущено оператором точек: {0}",
            "core.differs": "отличается: {0}",
            "core.lock": "время захвата",
            "core.fmt.comma": "{0}, {1}",
            "limit.usb.hs.vhsol": "Низкий уровень HS",
            "proc.board_bringup.title": "Ввод платы в работу (X-5)"
        }})J";
        std::ofstream(dir + "/en/help/index.md") << "# Contents\n";
        std::ofstream(dir + "/en/help/only_en.md") << "# English page\n";
        std::ofstream(dir + "/ru/help/index.md") << "# Содержание\n";
    }
    void TearDown() override {
        std::error_code ec;
        fs::remove_all(dir, ec);
    }
};

}  // namespace

TEST_F(LangTest, KeysAndFallback) {
    afe::Lang en = afe::Lang::load("en", dir), ru = afe::Lang::load("ru", dir);
    EXPECT_EQ(en.tr("dlg.ok"), "OK");
    EXPECT_EQ(ru.tr("dlg.ok"), "ОК");
    EXPECT_EQ(ru.name, "Русский");
    EXPECT_EQ(ru.decimal, ',');
    // missing in ru: English, recorded as a fallback
    EXPECT_EQ(ru.tr("only.en"), "English only");
    EXPECT_EQ(ru.fallbacks(), std::vector<std::string>{"only.en"});
    EXPECT_TRUE(en.fallbacks().empty());
    // missing everywhere: the key, recorded
    EXPECT_EQ(ru.tr("no.such.key"), "no.such.key");
    EXPECT_EQ(ru.missing(), std::vector<std::string>{"no.such.key"});
    EXPECT_TRUE(ru.has("only.en"));
    EXPECT_FALSE(ru.has("no.such.key"));
}

TEST_F(LangTest, PlaceholdersAndDecimal) {
    afe::Lang en = afe::Lang::load("en", dir), ru = afe::Lang::load("ru", dir);
    EXPECT_EQ(en.tr("status.reqs", {310}), "310 req/s");
    EXPECT_EQ(en.tr("val", {"V_CTL", 1.23456}), "V_CTL is 1.235 V");
    // reordered placeholders, decimal comma
    EXPECT_EQ(ru.tr("val", {"V_CTL", 1.23456}), "1,235 В - это V_CTL");
    EXPECT_EQ(ru.tr("hex", {0x3a}), "адрес 3Ah");
    // a placeholder without an argument stays visible
    EXPECT_EQ(en.tr("status.reqs"), "{0} req/s");
    EXPECT_EQ(ru.num(2.5, 2), "2,50");
    EXPECT_EQ(en.num(2.5, 2), "2.50");
    EXPECT_EQ(ru.fmt_g(0.000125), "0,000125");
    // only a '.' between digits is a decimal point
    EXPECT_EQ(ru.localize_numbers("v1.2: 3.25 V. ok, 1.5e-3, 2.5V, 10.6.2"), "v1.2: 3,25 V. ok, 1,5e-3, 2,5V, 10.6.2");
}

TEST_F(LangTest, Plurals) {
    afe::Lang en = afe::Lang::load("en", dir), ru = afe::Lang::load("ru", dir);
    EXPECT_EQ(en.tr_n("rows", 1, {1}), "1 row");
    EXPECT_EQ(en.tr_n("rows", 0, {0}), "0 rows");
    EXPECT_EQ(en.tr_n("rows", 2, {2}), "2 rows");
    const std::pair<int, const char*> cases[] = {{1, "строка"}, {2, "строки"}, {4, "строки"}, {5, "строк"}, {11, "строк"},
                                                 {12, "строк"}, {14, "строк"}, {21, "строка"}, {22, "строки"}, {25, "строк"},
                                                 {101, "строка"}, {111, "строк"}, {0, "строк"}};
    for (const auto& [n, w] : cases) EXPECT_EQ(ru.tr_n("rows", n, {n}), std::to_string(n) + " " + w) << n;
    EXPECT_EQ(ru.tr_n("rows", 1.5, {1.5}), "1,5 строки");   // fractions: other
}

TEST_F(LangTest, DataTextsByEnglish) {
    afe::Lang en = afe::Lang::load("en", dir), ru = afe::Lang::load("ru", dir);
    // synthesized data keys (shared/json): a limit and a procedure title
    EXPECT_EQ(en.english().at("limit.usb.hs.vhsol").as_string(), "HS low level");
    EXPECT_EQ(ru.tx("HS low level"), "Низкий уровень HS");
    EXPECT_EQ(ru.tx("all-in-one   board\n bring-up (X-5)"), "Ввод платы в работу (X-5)");   // white space squeezed
    EXPECT_EQ(en.tx("HS low level"), "HS low level");
    // core.* patterns: captures, numbers localized
    EXPECT_EQ(ru.tx("3 point(s) skipped by the operator"), "пропущено оператором точек: 3");
    EXPECT_EQ(ru.tx("differs: {'x': 1.5}"), "отличается: {'x': 1,5}");
    // a generic core.fmt.* pattern translates its parts
    EXPECT_EQ(ru.tx("lock time, HS low level"), "время захвата, Низкий уровень HS");
    // unknown: unchanged and recorded
    EXPECT_EQ(ru.tx("something new"), "something new");
    auto m = ru.missing();
    EXPECT_NE(std::find(m.begin(), m.end(), "text:something new"), m.end());
    // a "; " list of notes
    EXPECT_EQ(ru.tx_list("lock time; something new"), "время захвата; something new");
}

TEST_F(LangTest, Pseudo) {
    afe::Lang q = afe::Lang::load("qps", dir);
    std::string s = q.tr("status.reqs", {310});
    EXPECT_EQ(s.front(), '[');
    EXPECT_EQ(s.back(), ']');
    EXPECT_NE(s.find("310"), std::string::npos);      // the placeholder survived
    EXPECT_NE(s.find("\xc3\xa9"), std::string::npos);   // e accented
    EXPECT_GT(q.tr("only.en").size(), std::string("English only").size() * 13 / 10);
    EXPECT_EQ(q.tx("lock time").front(), '[');
    EXPECT_TRUE(q.fallbacks().empty());
}

TEST_F(LangTest, HelpAndAvailable) {
    afe::Lang ru = afe::Lang::load("ru", dir);
    EXPECT_EQ(fs::path(ru.help_file("index")), fs::path(dir) / "ru" / "help" / "index.md");
    EXPECT_EQ(fs::path(ru.help_file("only_en")), fs::path(dir) / "en" / "help" / "only_en.md");
    EXPECT_EQ(ru.help_file("none"), "");
    auto av = afe::Lang::available(dir);
    ASSERT_EQ(av.size(), 2u);
    EXPECT_EQ(av[0].first, "en");
    EXPECT_EQ(av[1].first, "ru");
    EXPECT_THROW(afe::Lang::load("xx", dir), std::exception);
}

TEST(LangShipped, EnglishLoadsAndCurrentSwaps) {
    afe::Lang en = afe::Lang::load("en");
    EXPECT_EQ(en.tr("app.title"), "AFE Test Bench");
    EXPECT_TRUE(en.missing().empty());
    for (const auto& [code, name] : afe::Lang::available()) {
        afe::Lang l = afe::Lang::load(code);
        EXPECT_FALSE(l.tr("app.title").empty()) << code;
    }
    auto old = afe::current_lang();
    afe::set_current_lang(std::make_shared<const afe::Lang>(afe::Lang::load("qps")));
    EXPECT_EQ(afe::tr("dlg.ok").front(), '[');
    afe::set_current_lang(old);
    EXPECT_EQ(afe::tr("dlg.ok"), "OK");
}
