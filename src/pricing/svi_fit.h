#ifndef STRIKELINE_PRICING_SVI_FIT_H_
#define STRIKELINE_PRICING_SVI_FIT_H_

#include <optional>
#include <span>

#include "pricing/contracts.h"
#include "pricing/svi.h"

namespace strikeline {

// What the market says about the curve at one strike.
struct SviPoint {
  double k = 0;  // ln(strike / future)
  double variance = 0;
  double weight = 0;
};

// The point of an option with this value, or nothing if no volatility gives it.
// With its weight, a squared error of the variance counts as much as the
// squared error of the price that it causes.
std::optional<SviPoint> MakeSviPoint(OptionType type, double future,
                                     double strike, double years, double value);

struct SviFit {
  SviCurve curve;
  double error = 0;  // the weighted mean of the squared errors of the variance
};

// The curve nearest to the points, of which there must be at least one with a
// weight. The search also begins at `last`, if there is one. The result may
// allow arbitrage.
//
// For a given m and sigma, w(k) is linear in the other three parameters, so the
// best of these can be calculated. That leaves two parameters to search, which
// works far better than a search for all five: these can stand in for each
// other, and the search would get lost among curves that are almost equally
// good.
SviFit FitSvi(std::span<const SviPoint> points,
              const std::optional<SviCurve>& last);

}  // namespace strikeline

#endif  // STRIKELINE_PRICING_SVI_FIT_H_
