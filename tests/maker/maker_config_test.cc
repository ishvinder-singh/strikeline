#include "maker/maker_config.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstddef>
#include <functional>
#include <string>
#include <vector>

#include "pricing/contracts.h"
#include "pricing/vol_surface.h"
#include "sim/sim_config.h"
#include "tests/maker/pit.h"
#include "world/world_config.h"

namespace strikeline {
namespace {

using testing::StartsWith;

TEST(MakerConfig, RefusesWhatCannotWork) {
  struct Case {
    std::string error;
    std::function<void(SimConfig&)> change;
  };
  const std::vector<Case> cases = {
      {"", [](SimConfig&) {}},
      {"vol_source", [](SimConfig& c) { c.maker.vol_source = "fitted"; }},
      {"",
       [](SimConfig& c) {
         c.maker.vol_source = "fitted";
         c.world.strikes = 5;
         c.world.throttle_limit = 7;
       }},
      {"fixed_vol", [](SimConfig& c) { c.maker.vol_source = "fixed"; }},
      {"",
       [](SimConfig& c) {
         c.maker.vol_source = "fixed";
         c.maker.fixed_vol = {0.2};
       }},
      // Three messages for all quotes, one for deleting, and one to spare.
      {"throttle_limit must be at least 5",
       [](SimConfig& c) { c.world.throttle_limit = 4; }},
      {"",
       [](SimConfig& c) {
         c.world.throttle_limit = 2;
         c.maker.policy = "batch";
       }},
      {"throttle_limit must be at least 2",
       [](SimConfig& c) {
         c.world.throttle_limit = 1;
         c.maker.policy = "batch";
       }},
      // 1.5 * 60 * 3 and one tick
      {"price_collar", [](SimConfig& c) { c.maker.price_collar = 280; }},
      {"", [](SimConfig& c) { c.maker.price_collar = 281; }},
      // A hedge is up to half the largest spread and one tick away.
      {"price_collar", [](SimConfig& c) { c.maker.max_future_spread = 18; }},
      {"", [](SimConfig& c) { c.maker.max_future_spread = 17; }},
  };
  for (const Case& test : cases) {
    SimConfig config = SmallPit();
    test.change(config);
    const std::string error =
        CheckMakerConfig(config.maker, MakeExchangeRules(config.world),
                         MakeContracts(config.world));
    if (test.error.empty()) {
      EXPECT_EQ(error, "");
    } else {
      EXPECT_THAT(error, StartsWith(test.error));
    }
  }
}

TEST(MakerConfig, FixedSurfaceHasTheSameVolatilityEverywhere) {
  SimConfig config;
  config.maker.fixed_vol = {0.18, 0.19, 0.20};
  const Contracts contracts = MakeContracts(config.world);
  const VolSurface surface = MakeFixedSurface(config.maker, contracts);
  for (std::size_t i = 0; i < 3; ++i) {
    const double vol = config.maker.fixed_vol[i];
    for (const double k : {-0.2, 0.0, 0.1}) {
      EXPECT_DOUBLE_EQ(surface.curves[i].Variance(k),
                       vol * vol * contracts.expiries()[i].years);
    }
  }
}

}  // namespace
}  // namespace strikeline
