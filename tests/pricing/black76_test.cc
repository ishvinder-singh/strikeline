#include "pricing/black76.h"

#include <fstream>

#include "gtest/gtest.h"
#include "pricing/contracts.h"

namespace strikeline {
namespace {

// The file comes from analysis/make_pricing_reference.py, which uses SciPy.
TEST(Pricing, MatchesReferenceGrid) {
  std::ifstream file(SL_TEST_DATA "/pricing_reference.txt");
  ASSERT_TRUE(file);
  double future = 0;
  double strike = 0;
  double days = 0;
  double volatility = 0;
  double call = 0;
  double put = 0;
  double delta = 0;
  double gamma = 0;
  double vega = 0;
  int cases = 0;
  while (file >> future >> strike >> days >> volatility >> call >> put >>
         delta >> gamma >> vega) {
    SCOPED_TRACE(testing::Message()
                 << "future " << future << ", strike " << strike << ", " << days
                 << " days, volatility " << volatility);
    const double years = days / 365;
    const double variance = volatility * volatility * years;
    const OptionPrice c =
        Black76(OptionType::kCall, future, strike, variance, years);
    const OptionPrice p =
        Black76(OptionType::kPut, future, strike, variance, years);
    ASSERT_NEAR(c.value, call, 1e-6);
    ASSERT_NEAR(p.value, put, 1e-6);
    ASSERT_NEAR(c.delta, delta, 1e-9);
    ASSERT_NEAR(p.delta, delta - 1, 1e-9);
    for (const OptionPrice& price : {c, p}) {
      ASSERT_NEAR(price.gamma, gamma, 1e-9 * gamma + 1e-15);
      ASSERT_NEAR(price.vega, vega, 1e-9 * vega + 1e-6);
    }
    ++cases;
  }
  EXPECT_EQ(cases, 10'000);
}

TEST(Pricing, ParityAndShape) {
  constexpr double kFuture = 500'025;
  constexpr double kStep = 2'500;
  for (const double days : {1.0, 30.0, 180.0, 1'000.0}) {
    for (const double volatility : {0.05, 0.18, 0.6}) {
      SCOPED_TRACE(testing::Message()
                   << days << " days, volatility " << volatility);
      const double years = days / 365;
      const double variance = volatility * volatility * years;
      const auto call = [&](double strike) {
        return Black76(OptionType::kCall, kFuture, strike, variance, years)
            .value;
      };
      for (int i = 100; i < 400; ++i) {
        const double strike = i * kStep;
        SCOPED_TRACE(testing::Message() << "strike " << strike);
        const double put =
            Black76(OptionType::kPut, kFuture, strike, variance, years).value;
        ASSERT_NEAR(call(strike) - put, kFuture - strike, 1e-6);
        ASSERT_LE(call(strike + kStep), call(strike) + 1e-6);
        ASSERT_GE(
            call(strike - kStep) - 2 * call(strike) + call(strike + kStep),
            -1e-6);
      }
    }
  }
}

TEST(Pricing, GreeksAreTheSlopesOfTheValue) {
  constexpr double kYears = 0.25;
  const auto value = [](OptionType type, double future, double volatility) {
    return Black76(type, future, 510'000, volatility * volatility * kYears,
                   kYears);
  };
  for (const OptionType type : {OptionType::kCall, OptionType::kPut}) {
    const OptionPrice price = value(type, 500'025, 0.2);
    const OptionPrice up = value(type, 500'026, 0.2);
    const OptionPrice down = value(type, 500'024, 0.2);
    EXPECT_NEAR(price.delta, (up.value - down.value) / 2, 1e-6);
    EXPECT_NEAR(price.gamma, (up.delta - down.delta) / 2, 1e-10);
    EXPECT_NEAR(price.vega,
                (value(type, 500'025, 0.2001).value -
                 value(type, 500'025, 0.1999).value) /
                    0.0002,
                0.1);
  }
}

}  // namespace
}  // namespace strikeline
