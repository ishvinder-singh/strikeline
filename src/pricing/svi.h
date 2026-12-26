#ifndef STRIKELINE_PRICING_SVI_H_
#define STRIKELINE_PRICING_SVI_H_

namespace strikeline {

// Gatheral's SVI curve: the total variance of one expiry's options,
//
//   w(k) = a + b * (rho * (k - m) + sqrt((k - m)^2 + sigma^2)),
//
// where k = ln(strike / future). `a` moves the curve up, `b` opens its wings,
// `rho` tilts it, `m` shifts it sideways, and `sigma` rounds its lowest point.
struct SviCurve {
  double a = 0;
  double b = 0;
  double rho = 0;
  double m = 0;
  double sigma = 0;

  bool operator==(const SviCurve&) const = default;
  [[nodiscard]] double Variance(double k) const;
};

// The whole curve times `factor`.
SviCurve Scale(const SviCurve& curve, double factor);

// Durrleman's function g(k). The curve gives the option prices of a probability
// distribution only if g is nowhere negative. Where it is, three strikes exist
// whose prices let anyone buy a butterfly spread for less than nothing.
double ButterflyDensity(const SviCurve& curve, double k);

// These check 81 points from `low` to `high`.
//
// Whether no butterfly spread is free, and the variance is positive everywhere,
// also beyond these points.
bool HasNoButterflyArbitrage(const SviCurve& curve, double low, double high);
// Whether options of the later expiry are worth at least as much as those of
// the earlier one at the same k.
bool HasNoCalendarArbitrage(const SviCurve& earlier, const SviCurve& later,
                            double low, double high);

}  // namespace strikeline

#endif  // STRIKELINE_PRICING_SVI_H_
