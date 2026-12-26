#include "pricing/implied_volatility.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <limits>
#include <optional>

#include "pricing/black76.h"
#include "pricing/contracts.h"

namespace strikeline {
namespace {

constexpr double kFuture = 500'025;

double Value(OptionType type, double strike, double years, double volatility) {
  return Black76(type, kFuture, strike, volatility * volatility * years, years)
      .value;
}

TEST(ImpliedVol, RoundTrip) {
  int cases = 0;
  for (const OptionType type : {OptionType::kCall, OptionType::kPut}) {
    const double sign = type == OptionType::kCall ? 1 : -1;
    for (const double years : {1.0 / 365, 30.0 / 365, 0.5, 3.0}) {
      for (int percent = 50; percent <= 200; percent += 5) {
        const double strike = kFuture * percent / 100;
        const double intrinsic = std::max(sign * (kFuture - strike), 0.0);
        for (const double volatility :
             {0.01, 0.02, 0.05, 0.12, 0.18, 0.3, 0.7, 1.5, 3.0}) {
          const double value = Value(type, strike, years, volatility);
          if (value < intrinsic + 0.01) continue;
          SCOPED_TRACE(testing::Message() << "strike " << strike << ", "
                                          << years << " years, " << volatility);
          const std::optional<double> result =
              ImpliedVolatility(type, kFuture, strike, years, value);
          if (!result) FAIL() << "no volatility";
          ASSERT_NEAR(Value(type, strike, years, *result), value, 1e-6);
          ++cases;
        }
      }
    }
  }
  EXPECT_GT(cases, 1'000);
}

TEST(ImpliedVol, IsNothingWithoutAVolatility) {
  const auto call = [](double value) {
    return ImpliedVolatility(OptionType::kCall, kFuture, 450'000, 0.25, value);
  };
  EXPECT_FALSE(call(kFuture - 450'000 - 10));  // below the intrinsic value
  EXPECT_FALSE(call(kFuture + 10));            // more than the future itself
  EXPECT_FALSE(call(-10));
  EXPECT_FALSE(call(std::numeric_limits<double>::quiet_NaN()));
  EXPECT_TRUE(call(Value(OptionType::kCall, 450'000, 0.25, 4.9)));
  EXPECT_FALSE(call(Value(OptionType::kCall, 450'000, 0.25, 5.1)));
}

}  // namespace
}  // namespace strikeline
