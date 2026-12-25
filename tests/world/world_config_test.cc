#include "world/world_config.h"

#include <string>
#include <vector>

#include "base/config.h"
#include "base/time.h"
#include "base/types.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "journal/records.h"
#include "pricing/contracts.h"
#include "world/script.h"

namespace strikeline {
namespace {

using ::testing::HasSubstr;

// The error that a file with these lines in [world] leads to.
std::string ErrorOf(const std::string& lines) {
  WorldConfig world;
  Config config;
  AddWorldKeys(config, world);
  const std::string error = config.Read("[world]\n" + lines);
  return error.empty() ? CheckWorldConfig(world) : error;
}

TEST(WorldConfig, DefaultsAreValidAndCanBeWrittenAndRead) {
  WorldConfig world;
  Config config;
  AddWorldKeys(config, world);
  EXPECT_EQ(CheckWorldConfig(world), "");
  const std::string text = config.Write();
  EXPECT_THAT(text, HasSubstr("\nsurface_1 = 0.00223693, 0.00426082, -0.55, 0, "
                              "0.1\n"));
  EXPECT_THAT(text, HasSubstr("\nexchange_cost = 500ns\n"));
  EXPECT_THAT(text, testing::Not(HasSubstr("moves_file")));
  EXPECT_EQ(config.Read(text), "");
  EXPECT_EQ(config.Write(), text);
}

TEST(WorldConfig, RefusesWhatDoesNotFitTogether) {
  EXPECT_EQ(ErrorOf(""), "");
  EXPECT_THAT(ErrorOf("start_price = 500000"), HasSubstr("between two ticks"));
  EXPECT_THAT(ErrorOf("expiry_days = 30, 30, 60"), HasSubstr("ascend"));
  EXPECT_THAT(ErrorOf("expiry_days = 1, 2, 3, 4, 5"), HasSubstr("at most 4"));
  EXPECT_THAT(ErrorOf("expiry_days = 30"), HasSubstr("one value for each"));
  EXPECT_THAT(ErrorOf("strikes = 4"), HasSubstr("odd"));
  EXPECT_THAT(ErrorOf("strike_step = 2500, 5000, 7505"), HasSubstr("multiple"));
  EXPECT_THAT(ErrorOf("strike_step = 2500, 5000, 32000"), HasSubstr("above 0"));
  EXPECT_THAT(ErrorOf("surface_2 = 0.1, 0.1"), HasSubstr("five values"));
  EXPECT_THAT(ErrorOf("surface_1 = 0.002, 0.004, 0, 0, 0"),
              HasSubstr("sigma must"));
  // Wings this steep would make deep options cheaper than closer ones.
  EXPECT_THAT(ErrorOf("surface_3 = 0.0165, 3, -0.45, 0, 0.001"),
              HasSubstr("surface_3 allows butterfly"));
  // Good at the strikes, but far away the variance would be below 0.
  EXPECT_THAT(ErrorOf("surface_1 = 0.00223693, 0.00426082, -1.5, 0, 0.1"),
              HasSubstr("surface_1 allows butterfly"));
  EXPECT_THAT(ErrorOf("surface_2 = 0.001, 0.004, -0.5, 0, 0.1"),
              HasSubstr("surface_2 allows calendar"));
  EXPECT_THAT(ErrorOf("[exchange]\nsnapshot_interval_fut = 10us"),
              HasSubstr("snapshot interval"));
}

TEST(WorldConfig, CentresTheStrikes) {
  WorldConfig world;
  world.start_price = 501'325;
  const Contracts contracts = MakeContracts(world);
  EXPECT_EQ(contracts.option_count(), 198u);
  // 5013.25 is nearer to 5025 than to 5000.
  EXPECT_EQ(contracts.lowest_strike(0), Price(502'500 - 16 * 2'500));
  EXPECT_EQ(contracts.option(3 * 2 * 33).strike, Price(502'500 + 16 * 7'500));
}

TEST(WorldScript, ReadsMovesAndTrades) {
  WorldScript script;
  ASSERT_EQ(
      ReadMoves("# time, value\n0us, 500025\n50300us, 499025 # down\n", script),
      "");
  const auto moves = script.moves.value_or(std::vector<ScriptedMove>{});
  ASSERT_EQ(moves.size(), 2u);
  EXPECT_EQ(moves[1].time, 50'300 * kMicrosecond);
  EXPECT_EQ(moves[1].value, Price(499'025));

  ASSERT_EQ(ReadTrades("1ms, ordinary, 3, sell, 1\n1ms, sniper, 0, buy, 10\n",
                       WorldConfig{}, script),
            "");
  const auto trades = script.trades.value_or(std::vector<ScriptedTrade>{});
  ASSERT_EQ(trades.size(), 2u);
  EXPECT_EQ(trades[0].instrument, 3);
  EXPECT_EQ(trades[0].side, Side::kAsk);
  EXPECT_EQ(trades[0].trader, TraderKind::kOrdinary);
  EXPECT_EQ(trades[1].trader, TraderKind::kSniper);
  EXPECT_EQ(trades[1].side, Side::kBid);
  EXPECT_EQ(trades[1].qty, 10);
}

TEST(WorldScript, NamesTheLineOfAnError) {
  WorldScript script;
  const auto moves = [&](const char* text) { return ReadMoves(text, script); };
  EXPECT_THAT(moves("1ms, 500025\n\n2ms"), HasSubstr("line 3: expected 2"));
  EXPECT_THAT(moves("2ms, 500025\n1ms, 500025"), HasSubstr("must ascend"));
  EXPECT_THAT(moves("1, 500025"), HasSubstr("with a unit"));
  EXPECT_THAT(moves("1ms, 500000"), HasSubstr("not a value of the future"));
  EXPECT_THAT(moves("1ms, 25"), HasSubstr("not a value of the future"));
  EXPECT_THAT(moves("1ms, x"), HasSubstr("not a whole number"));

  WorldConfig world;
  const auto trades = [&](const char* text) {
    return ReadTrades(text, world, script);
  };
  EXPECT_THAT(trades("1ms, maker, 1, buy, 1"), HasSubstr("neither"));
  EXPECT_THAT(trades("1ms, sniper, 199, buy, 1"), HasSubstr("instrument"));
  EXPECT_THAT(trades("1ms, sniper, 1, bid, 1"), HasSubstr("neither"));
  EXPECT_THAT(trades("1ms, sniper, 1, buy, 0"), HasSubstr("quantity"));
  world.snipers = 0;
  EXPECT_THAT(trades("1ms, sniper, 1, buy, 1"), HasSubstr("no sniper"));
}

}  // namespace
}  // namespace strikeline
