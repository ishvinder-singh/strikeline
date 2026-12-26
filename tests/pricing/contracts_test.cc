#include "pricing/contracts.h"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "base/types.h"
#include "gtest/gtest.h"
#include "pricing/black76.h"
#include "pricing/vol_surface.h"

namespace strikeline {
namespace {

constexpr std::array<Contracts::Expiry, 2> kExpiries = {
    {{.years = 0.1, .strike_step = 2'500},
     {.years = 0.5, .strike_step = 5'000}}};

TEST(Contracts, AscendByExpiryStrikeAndType) {
  const Contracts contracts(kExpiries, 3, Price(500'000));
  ASSERT_EQ(contracts.option_count(), 12u);
  const auto expect = [&](InstrumentId id, std::int32_t strike,
                          std::size_t expiry, OptionType type) {
    EXPECT_EQ(contracts.option(id).strike, Price(strike)) << id;
    EXPECT_EQ(contracts.option(id).expiry, expiry) << id;
    EXPECT_EQ(contracts.option(id).type, type) << id;
  };
  expect(1, 497'500, 0, OptionType::kCall);
  expect(2, 497'500, 0, OptionType::kPut);
  expect(3, 500'000, 0, OptionType::kCall);
  expect(6, 502'500, 0, OptionType::kPut);
  expect(7, 495'000, 1, OptionType::kCall);
  expect(12, 505'000, 1, OptionType::kPut);
  EXPECT_EQ(contracts.lowest_strike(1), Price(495'000));
}

TEST(VolSurface, AppliesFactorAndBump) {
  VolSurface surface;
  // 20% for half a year at every strike.
  surface.curves[1] = {.a = 0.02, .b = 0, .rho = 0, .m = 0, .sigma = 0.1};
  const auto volatility = [&](double k) {
    return std::sqrt(surface.Variance(1, 0.5, k) / 0.5);
  };
  EXPECT_NEAR(volatility(0.1), 0.2, 1e-15);
  surface.factor = 1.21;
  EXPECT_NEAR(volatility(0.1), 0.22, 1e-15);
  surface.bumped = true;
  EXPECT_NEAR(volatility(0.1), 0.22 + 0.01 * std::tanh(1.0), 1e-15);
  EXPECT_NEAR(volatility(-0.2), 0.22 - 0.01 * std::tanh(2.0), 1e-15);
  EXPECT_NEAR(volatility(0), 0.22, 1e-15);
}

TEST(VolSurface, PricesAnOption) {
  const Contracts contracts(kExpiries, 3, Price(500'000));
  VolSurface surface;
  surface.curves[1] = {.a = 0.02, .b = 0, .rho = 0, .m = 0, .sigma = 0.1};
  const OptionPrice price =
      PriceOption(contracts, contracts.option(12), surface, 500'025, 1.1);
  const OptionPrice expected =
      Black76(OptionType::kPut, 500'025, 505'000, 0.22 * 0.22 * 0.5, 0.5);
  EXPECT_NEAR(price.value, expected.value, 1e-6);
  EXPECT_NEAR(price.vega, expected.vega, 1e-6);
}

TEST(VolSurface, PricesAllOptionsAsOneByOne) {
  const Contracts contracts(kExpiries, 33, Price(500'000));
  for (const bool bumped : {false, true}) {
    VolSurface surface{.factor = 1.07, .bumped = bumped};
    surface.curves[0] = {.a = 2e-3, .b = 4e-3, .rho = -0.5, .sigma = 0.1};
    surface.curves[1] = {.a = 1e-2, .b = 9e-3, .rho = -0.5, .sigma = 0.2};
    std::vector<OptionPrice> prices(3);
    PriceAll(contracts, surface, 500'025, prices);
    ASSERT_EQ(prices.size(), contracts.option_count());
    for (std::size_t i = 0; i < prices.size(); ++i) {
      const OptionPrice one = PriceOption(
          contracts, contracts.option(static_cast<InstrumentId>(i + 1)),
          surface, 500'025);
      EXPECT_EQ(prices[i].value, one.value) << i;
      EXPECT_EQ(prices[i].delta, one.delta) << i;
      EXPECT_EQ(prices[i].gamma, one.gamma) << i;
      EXPECT_EQ(prices[i].vega, one.vega) << i;
    }
  }
}

}  // namespace
}  // namespace strikeline
