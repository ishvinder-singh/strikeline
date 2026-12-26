#include "pricing/svi_fit.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <fstream>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "base/math_functions.h"
#include "base/random.h"
#include "pricing/black76.h"
#include "pricing/contracts.h"
#include "pricing/svi.h"
#include "pricing/vol_surface.h"

namespace strikeline {
namespace {

constexpr double kFuture = 500'025;
constexpr int kStrikes = 33;
constexpr int kMiddle = 16;  // the strike at the money

double Between(Random& random, double low, double high) {
  return low + (high - low) * random.Uniform();
}

// An expiry with a random curve of a plausible shape and no free butterfly.
struct Expiry {
  double years = 0;
  VolSurface surface;

  [[nodiscard]] double Volatility(double k) const {
    return std::sqrt(surface.Variance(0, years, k) / years);
  }
};

Expiry RandomExpiry(Random& random) {
  while (true) {
    Expiry expiry{.years = Between(random, 0.02, 0.52), .surface = {}};
    const double volatility = Between(random, 0.12, 0.32);
    const double middle = volatility * volatility * expiry.years;
    SviCurve& curve = expiry.surface.curves[0];
    curve.rho = Between(random, -0.8, -0.1);
    curve.sigma = Between(random, 0.05, 0.2);
    curve.m = Between(random, -0.05, 0.05);
    curve.b = middle * Between(random, 0.8, 2.8);
    curve.a = std::max(0.0, middle - curve.Variance(0));
    if (HasNoButterflyArbitrage(curve, -0.3, 0.3)) return expiry;
  }
}

double StrikeAt(int i) { return kFuture * Exp(0.0125 * (i - kMiddle)); }

OptionType OutOfTheMoney(double strike) {
  return strike >= kFuture ? OptionType::kCall : OptionType::kPut;
}

// The largest error of a fit to the exact values, in volatility points.
double LargestError(const Expiry& expiry) {
  std::vector<SviPoint> points;
  for (int i = 0; i < kStrikes; ++i) {
    const double strike = StrikeAt(i);
    const OptionType type = OutOfTheMoney(strike);
    const double variance =
        expiry.surface.Variance(0, expiry.years, Log(strike / kFuture));
    const double value =
        Black76(type, kFuture, strike, variance, expiry.years).value;
    // Too cheap to say anything about the volatility.
    if (const auto point =
            MakeSviPoint(type, kFuture, strike, expiry.years, value)) {
      points.push_back(*point);
    }
  }
  const SviCurve fitted = FitSvi(points, std::nullopt).curve;
  double largest = 0;
  for (int i = 0; i < kStrikes; ++i) {
    const double k = Log(StrikeAt(i) / kFuture);
    const double volatility = std::sqrt(fitted.Variance(k) / expiry.years);
    largest = std::max(largest, std::abs(volatility - expiry.Volatility(k)));
  }
  return 100 * largest;
}

// The value that only 1% of these exceed.
double Percentile99(std::vector<double> values) {
  std::ranges::sort(values);
  return values[values.size() * 99 / 100];
}

TEST(Svi, RecoversExactCurves) {
  Random random(1, 1, 1);
  std::vector<double> errors;
  errors.reserve(2'000);
  for (int i = 0; i < 2'000; ++i)
    errors.push_back(LargestError(RandomExpiry(random)));
  const double error = Percentile99(errors);
  RecordProperty("error", std::to_string(error));
  EXPECT_LE(error, 0.01);
}

TEST(Svi, ToleratesOtherShapes) {
  Random random(1, 1, 2);
  std::vector<double> errors;
  for (int i = 0; i < 1'000; ++i) {
    Expiry expiry = RandomExpiry(random);
    expiry.surface.bumped = true;
    errors.push_back(LargestError(expiry));
  }
  const double error = Percentile99(errors);
  RecordProperty("error", std::to_string(error));
  EXPECT_LE(error, 1.0);
}

// The default surface and contracts, and the noise of the two background
// quoters. The market maker's half spread covers the error of the fit.
TEST(Svi, ToleratesNoise) {
  constexpr double kNoise = 0.0025;
  constexpr double kHalfSpread = 120;
  constexpr double kTick = 10;
  struct Case {
    double days = 0;
    double strike_step = 0;
    SviCurve curve;
  };
  constexpr std::array<Case, 3> kCases = {{
      {30, 2'500, {0.00223693, 0.00426082, -0.55, 0, 0.10}},
      {90, 5'000, {0.00747715, 0.00890137, -0.50, 0, 0.16}},
      {180, 7'500, {0.01647123, 0.01479452, -0.45, 0, 0.22}},
  }};
  Random random(1, 1, 3);
  for (const Case& expiry : kCases) {
    const double years = expiry.days / 365;
    std::vector<double> errors;
    for (int seed = 0; seed < 1'000; ++seed) {
      std::vector<SviPoint> points;
      const auto strike_at = [&](int i) {
        return 500'000 + expiry.strike_step * (i - kMiddle);
      };
      const auto value_at = [&](int i, const SviCurve& curve, double scale) {
        const double strike = strike_at(i);
        const double variance = curve.Variance(Log(strike / kFuture));
        return Black76(OutOfTheMoney(strike), kFuture, strike,
                       variance * scale * scale, years)
            .value;
      };
      for (int i = 0; i < kStrikes; ++i) {
        double bid = 0;
        double ask = 1e9;
        for (int quoter = 0; quoter < 2; ++quoter) {
          const double value =
              value_at(i, expiry.curve, 1 + kNoise * random.Normal());
          bid =
              std::max(bid, std::floor((value - kHalfSpread) / kTick) * kTick);
          ask = std::min(ask, std::ceil((value + kHalfSpread) / kTick) * kTick);
        }
        if (bid <= 0) continue;
        const double strike = strike_at(i);
        if (const auto point = MakeSviPoint(OutOfTheMoney(strike), kFuture,
                                            strike, years, (bid + ask) / 2)) {
          points.push_back(*point);
        }
      }
      const SviCurve fitted = FitSvi(points, std::nullopt).curve;
      double largest = 0;
      for (int i = 0; i < kStrikes; ++i) {
        largest = std::max(largest, std::abs(value_at(i, fitted, 1) -
                                             value_at(i, expiry.curve, 1)));
      }
      errors.push_back(largest);
    }
    const double error = Percentile99(errors);
    RecordProperty("error_" + std::to_string(static_cast<int>(expiry.days)),
                   std::to_string(error));
    EXPECT_LE(error, 60) << expiry.days << " days";
  }
}

// The file comes from analysis/make_svi_reference.py, which uses SciPy. Each
// line has the least error that a global search has found, and the points.
TEST(Svi, IsAsGoodAsAGlobalSearch) {
  std::ifstream file(SL_TEST_DATA "/svi_reference.txt");
  ASSERT_TRUE(file);
  double least = 0;
  int curves = 0;
  while (file >> least) {
    std::vector<SviPoint> points(kStrikes);
    for (SviPoint& point : points)
      file >> point.k >> point.variance >> point.weight;
    ASSERT_TRUE(file);
    const double error = FitSvi(points, std::nullopt).error;
    EXPECT_LE(error, 1.01 * least) << "curve " << curves;
    // Otherwise the search was not global.
    EXPECT_GE(error, 0.99 * least) << "curve " << curves;
    ++curves;
  }
  EXPECT_EQ(curves, 200);
}

TEST(Svi, WeighsErrorsByTheirPrice) {
  constexpr double kYears = 0.25;
  for (const double strike : {430'000.0, 500'000.0, 560'000.0}) {
    const OptionType type = OutOfTheMoney(strike);
    const auto value_at = [&](double variance) {
      return Black76(type, kFuture, strike, variance, kYears).value;
    };
    constexpr double kVariance = 0.2 * 0.2 * kYears;
    constexpr double kError = 1e-6;
    const auto point =
        MakeSviPoint(type, kFuture, strike, kYears, value_at(kVariance));
    if (!point) FAIL() << "no point";
    EXPECT_DOUBLE_EQ(point->k, Log(strike / kFuture));
    EXPECT_NEAR(point->variance, kVariance, 1e-10);
    const double price_error =
        (value_at(kVariance + kError) - value_at(kVariance - kError)) / 2;
    EXPECT_NEAR(std::sqrt(point->weight) * kError, price_error,
                1e-4 * price_error);
  }
  EXPECT_FALSE(MakeSviPoint(OptionType::kCall, kFuture, 430'000, kYears, 10));
}

TEST(Svi, SearchesFromTheLastFit) {
  // Two different curves are better than all near them, and the fixed starting
  // points lead to the worse one.
  constexpr std::array<double, 9> kVariances = {
      0.0503, 0.0465, 0.0365, 0.0223, 0.0564, 0.0395, 0.0450, 0.0188, 0.0636};
  std::vector<SviPoint> points;
  for (std::size_t i = 0; i < kVariances.size(); ++i) {
    points.push_back({.k = 0.1 * (static_cast<double>(i) - 4),
                      .variance = kVariances[i],
                      .weight = 1});
  }
  const double without = FitSvi(points, std::nullopt).error;
  const double with = FitSvi(points, SviCurve{.m = 0.34, .sigma = 0.052}).error;
  EXPECT_LT(with, 0.75 * without);
}

double ErrorOf(const SviCurve& curve, std::span<const SviPoint> points) {
  double sum = 0;
  double weights = 0;
  for (const SviPoint& point : points) {
    const double error = curve.Variance(point.k) - point.variance;
    sum += point.weight * error * error;
    weights += point.weight;
  }
  return sum / weights;
}

// With the points far from any curve, the best one often lies at the bounds.
TEST(Svi, FindsTheBestCurveWithinTheBounds) {
  Random random(1, 1, 4);
  std::array<int, 3> at_bound{};  // of a, of b, of rho
  for (int run = 0; run < 300; ++run) {
    std::vector<SviPoint> points;
    double highest = 0;
    const double tilt = Between(random, -6, 6);
    const double size = Between(random, 0.02, 0.5);
    for (int i = 0; i < 9; ++i) {
      const double k = 0.05 * (i - 4);
      const double variance =
          std::max(0.001, size * (1 + tilt * k + 0.3 * random.Normal()));
      highest = std::max(highest, variance);
      points.push_back(
          {.k = k, .variance = variance, .weight = random.Uniform()});
    }
    const SviFit fit = FitSvi(points, std::nullopt);
    const SviCurve& best = fit.curve;
    ASSERT_NEAR(ErrorOf(best, points), fit.error, 1e-9);
    ASSERT_GE(best.a, 0);
    ASSERT_LE(best.a, highest);
    ASSERT_GE(best.b, 0);
    ASSERT_LE(std::abs(best.rho), 1);
    ASSERT_LE(best.b * (1 + std::abs(best.rho)), 2 + 1e-9);
    at_bound[0] += best.a == 0 || best.a == highest ? 1 : 0;
    at_bound[1] += best.b * (1 + std::abs(best.rho)) > 2 - 1e-9 ? 1 : 0;
    at_bound[2] += std::abs(best.rho) > 1 - 1e-9 ? 1 : 0;

    // No other a, b and rho may be better.
    for (int i = 0; i < 2'000; ++i) {
      const double reach = std::pow(10, -Between(random, 0, 6));
      SviCurve other = best;
      other.a += reach * highest * random.Normal();
      other.b += reach * random.Normal();
      other.rho += reach * random.Normal();
      other.a = std::clamp(other.a, 0.0, highest);
      other.rho = std::clamp(other.rho, -1.0, 1.0);
      other.b = std::clamp(other.b, 0.0, 2 / (1 + std::abs(other.rho)));
      ASSERT_GE(ErrorOf(other, points), fit.error - 1e-12) << "run " << run;
    }
  }
  for (const int count : at_bound) EXPECT_GT(count, 10);
}

}  // namespace
}  // namespace strikeline
