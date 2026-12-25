#include "base/config.h"

#include <cstdint>
#include <string>
#include <vector>

#include "base/time.h"
#include "gtest/gtest.h"

namespace strikeline {
namespace {

struct Settings {
  std::int64_t quote_size = 10;
  TimeNs gap_grace = 200 * kMicrosecond;
  double skew = 0.05;
  std::vector<double> fixed_vol = {0.18, 0.19};
  std::string gap_action = "delete";
  std::string moves_file;
};

Config Register(Settings& settings) {
  Config config;
  config.AddInteger("maker", "quote_size", &settings.quote_size, 1, 1000);
  config.AddTime("maker", "gap_grace", &settings.gap_grace, 0, kSecond);
  config.AddReal("maker", "skew", &settings.skew, 0, 100);
  config.AddRealList("maker", "fixed_vol", &settings.fixed_vol, 0.01, 3);
  config.AddChoice("maker", "gap_action", &settings.gap_action,
                   {"keep", "widen", "delete"});
  config.AddText("world", "moves_file", &settings.moves_file);
  return config;
}

std::string ErrorOf(const std::string& text) {
  Settings settings;
  return Register(settings).Read(text);
}

TEST(Config, ReadsEveryType) {
  Settings settings;
  Config config = Register(settings);
  EXPECT_EQ(config.Read("# comment\n\n[maker]\r\nquote_size=25 # more\n  "
                        "gap_grace = 1 ms\nskew = 1.5e-1\n"
                        "fixed_vol = 0.2, 0.3,0.4\ngap_action = "
                        "widen\n[world]\nmoves_file = a/b c.txt"),
            "");
  EXPECT_EQ(settings.quote_size, 25);
  EXPECT_EQ(settings.gap_grace, kMillisecond);
  EXPECT_EQ(settings.skew, 0.15);
  EXPECT_EQ(settings.fixed_vol, (std::vector<double>{0.2, 0.3, 0.4}));
  EXPECT_EQ(settings.gap_action, "widen");
  EXPECT_EQ(settings.moves_file, "a/b c.txt");
}

TEST(Config, KeepsDefaultsForMissingKeys) {
  Settings settings;
  EXPECT_EQ(Register(settings).Read("[maker]\nskew = 1\n"), "");
  EXPECT_EQ(settings.quote_size, 10);
  EXPECT_EQ(settings.gap_grace, 200 * kMicrosecond);
}

TEST(Config, NamesTheLineOfAnError) {
  EXPECT_EQ(ErrorOf("[maker]\n\nsize = 1\n"),
            "line 3: unknown key 'size' in section 'maker'");
  EXPECT_EQ(ErrorOf("quote_size = 1"),
            "line 1: unknown key 'quote_size' in section ''");
  EXPECT_EQ(ErrorOf("[world]\nquote_size = 1"),
            "line 2: unknown key 'quote_size' in section 'world'");
  EXPECT_EQ(ErrorOf("[makers]"), "line 1: unknown section 'makers'");
  EXPECT_EQ(ErrorOf("[maker"), "line 1: missing ']'");
  EXPECT_EQ(ErrorOf("[maker]\nquote_size"), "line 2: expected 'key = value'");
  EXPECT_EQ(ErrorOf("[maker]\nskew = 1\nskew = 1"),
            "line 3: repeated key 'skew'");
}

TEST(Config, RejectsBadValues) {
  const auto error = [](const std::string& line) {
    return ErrorOf("[maker]\n" + line);
  };
  EXPECT_EQ(error("quote_size = 1.5"),
            "line 2: quote_size: '1.5' is not a whole number");
  EXPECT_EQ(error("quote_size = 0"),
            "line 2: quote_size: 0 is not between 1 and 1000");
  EXPECT_EQ(error("quote_size ="),
            "line 2: quote_size: '' is not a whole number");
  EXPECT_EQ(error("quote_size = 99999999999999999999"),
            "line 2: quote_size: '99999999999999999999' is not a whole number");
  EXPECT_EQ(error("gap_grace = 200"),
            "line 2: gap_grace: '200' is not a whole number with a unit (ns, "
            "us, ms, s)");
  EXPECT_EQ(error("gap_grace = 2s"),
            "line 2: gap_grace: 2000000000 is not between 0 and 1000000000 ns");
  EXPECT_EQ(error("gap_grace = 9999999999999s"),
            "line 2: gap_grace: '9999999999999s' is out of range");
  EXPECT_EQ(error("gap_grace = -1s"),
            "line 2: gap_grace: '-1s' is out of range");
  EXPECT_EQ(error("skew = nan"), "line 2: skew: nan is not between 0 and 100");
  EXPECT_EQ(error("fixed_vol = 0.2,"), "line 2: fixed_vol: '' is not a number");
  EXPECT_EQ(error("fixed_vol = 0.2, 4"),
            "line 2: fixed_vol: 4 is not between 0.01 and 3");
  EXPECT_EQ(error("gap_action = stop"),
            "line 2: gap_action: 'stop' is not one of keep widen delete");
}

TEST(Config, WritesWhatItReads) {
  Settings settings;
  settings.skew = 0.1 + 0.2;  // has no short decimal form
  settings.moves_file = "moves.txt";
  const std::string text = Register(settings).Write();
  Settings copy;
  EXPECT_EQ(Register(copy).Read(text), "");
  EXPECT_EQ(copy.skew, settings.skew);
  EXPECT_EQ(Register(copy).Write(), text);
}

TEST(Config, DoesNotWritePaths) {
  std::string path;
  std::string text;
  Config config;
  config.AddPath("world", "moves_file", &path);
  config.AddText("world", "note", &text);
  EXPECT_EQ(config.Read("[world]\nmoves_file = a.txt\nnote = b"), "");
  EXPECT_EQ(path, "a.txt");
  EXPECT_EQ(config.Write(), "[world]\nnote = b\n");
}

}  // namespace
}  // namespace strikeline
