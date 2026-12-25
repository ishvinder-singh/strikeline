#include "pricing/implied_volatility.h"

#include <algorithm>
#include <cmath>
#include <optional>

#include "base/math_functions.h"
#include "pricing/black76.h"
#include "pricing/contracts.h"

namespace strikeline {

std::optional<double> ImpliedVolatility(OptionType type, double future,
                                        double strike, double years,
                                        double value) {
  constexpr int kMaxSteps = 60;
  constexpr double kPrecision = 1e-7;  // of the value
  const auto price_at = [&](double volatility) {
    return Black76(type, future, strike, volatility * volatility * years,
                   years);
  };
  double low = 0.001;
  double high = 5;
  if (!(value >= price_at(low).value && value <= price_at(high).value))
    return std::nullopt;
  // Here the value rises the fastest. It is convex below this volatility and
  // concave above it, so from here Newton's method never jumps over the result.
  double volatility = std::clamp(
      std::sqrt(2 * std::abs(Log(future / strike)) / years), low, high);
  for (int step = 0; step < kMaxSteps; ++step) {
    const OptionPrice price = price_at(volatility);
    const double error = price.value - value;
    if (std::abs(error) <= kPrecision) return volatility;
    (error > 0 ? high : low) = volatility;
    // Rounding can still lead it astray where the value hardly changes.
    volatility -= error / price.vega;
    if (!(volatility > low && volatility < high)) volatility = (low + high) / 2;
  }
  return std::nullopt;
}

}  // namespace strikeline
