#include "pricing/svi.h"

#include <cmath>

namespace strikeline {
namespace {

template <class Check>
bool HoldsAtAllPoints(double low, double high, Check check) {
  constexpr int kSteps = 80;
  for (int i = 0; i <= kSteps; ++i) {
    if (!check(low + (high - low) * i / kSteps)) return false;
  }
  return true;
}

// Over all k, if b >= 0 and |rho| <= 1. Otherwise there is none.
double LowestVariance(const SviCurve& curve) {
  return curve.a + curve.b * curve.sigma * std::sqrt(1 - curve.rho * curve.rho);
}

}  // namespace

double SviCurve::Variance(double k) const {
  const double x = k - m;
  return a + b * (rho * x + std::sqrt(x * x + sigma * sigma));
}

SviCurve Scale(const SviCurve& curve, double factor) {
  SviCurve scaled = curve;
  scaled.a *= factor;
  scaled.b *= factor;
  return scaled;
}

double ButterflyDensity(const SviCurve& curve, double k) {
  const double x = k - curve.m;
  const double root = std::sqrt(x * x + curve.sigma * curve.sigma);
  const double w = curve.Variance(k);
  const double slope = curve.b * (curve.rho + x / root);
  const double curvature =
      curve.b * curve.sigma * curve.sigma / (root * root * root);
  const double tilt = 1 - k * slope / (2 * w);
  return tilt * tilt - slope * slope / 4 * (1 / w + 0.25) + curvature / 2;
}

bool HasNoButterflyArbitrage(const SviCurve& curve, double low, double high) {
  if (curve.b < 0 || std::abs(curve.rho) > 1 || LowestVariance(curve) <= 0)
    return false;
  return HoldsAtAllPoints(low, high, [&curve](double k) {
    return ButterflyDensity(curve, k) >= 0;
  });
}

bool HasNoCalendarArbitrage(const SviCurve& earlier, const SviCurve& later,
                            double low, double high) {
  return HoldsAtAllPoints(low, high, [&](double k) {
    return later.Variance(k) >= earlier.Variance(k);
  });
}

}  // namespace strikeline
