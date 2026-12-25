#include "pricing/svi.h"

#include <cmath>

#include "gtest/gtest.h"

namespace strikeline {
namespace {

// Volatility at the money 18% over 30 days, with the lowest strikes dearest.
constexpr SviCurve kMonth = {
    .a = 0.00223693, .b = 0.00426082, .rho = -0.55, .m = 0, .sigma = 0.10};

TEST(Svi, HasTheShapeOfItsParameters) {
  constexpr SviCurve kCurve = {
      .a = 0.01, .b = 0.1, .rho = -0.4, .m = 0.05, .sigma = 0.2};
  EXPECT_DOUBLE_EQ(kCurve.Variance(0.05), 0.01 + 0.1 * 0.2);
  // Far away, the wings are straight lines with slopes b * (rho -+ 1).
  EXPECT_NEAR(kCurve.Variance(1'001) - kCurve.Variance(1'000), 0.06, 1e-6);
  EXPECT_NEAR(kCurve.Variance(-1'001) - kCurve.Variance(-1'000), 0.14, 1e-6);
  EXPECT_DOUBLE_EQ(Scale(kCurve, 1.1).Variance(0.3),
                   1.1 * kCurve.Variance(0.3));
}

TEST(Svi, ButterflyDensityMatchesNumericalDerivatives) {
  constexpr double kStep = 1e-4;
  for (int i = -6; i <= 6; ++i) {
    const double k = 0.05 * i;
    const double w = kMonth.Variance(k);
    const double up = kMonth.Variance(k + kStep);
    const double down = kMonth.Variance(k - kStep);
    const double slope = (up - down) / (2 * kStep);
    const double curvature = (up - 2 * w + down) / (kStep * kStep);
    const double expected = std::pow(1 - k * slope / (2 * w), 2) -
                            slope * slope / 4 * (1 / w + 0.25) + curvature / 2;
    EXPECT_NEAR(ButterflyDensity(kMonth, k), expected, 1e-5) << k;
  }
}

TEST(Svi, FindsButterflyArbitrage) {
  EXPECT_TRUE(HasNoButterflyArbitrage(kMonth, -0.3, 0.3));
  // Axel Vogt's example in Gatheral and Jacquier, "Arbitrage-free SVI
  // volatility surfaces": a harmless look, but free butterflies near k = 0.8.
  constexpr SviCurve kVogt = {
      .a = -0.0410, .b = 0.1331, .rho = 0.3060, .m = 0.3586, .sigma = 0.4153};
  EXPECT_FALSE(HasNoButterflyArbitrage(kVogt, -1.5, 1.5));
  EXPECT_TRUE(HasNoButterflyArbitrage(kVogt, -0.5, 0.3));
  // The variance is negative at k = 0.
  constexpr SviCurve kNegative = {
      .a = -0.02, .b = 0.1, .rho = 0, .m = 0, .sigma = 0.1};
  EXPECT_FALSE(HasNoButterflyArbitrage(kNegative, -0.1, 0.1));
}

TEST(Svi, FindsCalendarArbitrage) {
  const SviCurve higher = Scale(kMonth, 1.2);
  EXPECT_TRUE(HasNoCalendarArbitrage(kMonth, higher, -0.3, 0.3));
  EXPECT_TRUE(HasNoCalendarArbitrage(kMonth, kMonth, -0.3, 0.3));
  EXPECT_FALSE(HasNoCalendarArbitrage(higher, kMonth, -0.3, 0.3));
  // Higher in the middle, but the other curve's left wing is steeper.
  SviCurve flat = kMonth;
  flat.b = 0;
  flat.a = 0.003;
  EXPECT_TRUE(HasNoCalendarArbitrage(kMonth, flat, -0.02, 0.02));
  EXPECT_FALSE(HasNoCalendarArbitrage(kMonth, flat, -0.3, 0.02));
}

}  // namespace
}  // namespace strikeline
