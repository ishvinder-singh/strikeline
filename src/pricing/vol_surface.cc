#include "pricing/vol_surface.h"

#include <cmath>
#include <cstddef>

#include "base/math_functions.h"
#include "pricing/black76.h"
#include "pricing/contracts.h"

namespace strikeline {

double VolSurface::Variance(std::size_t expiry, double years, double k) const {
  const double variance = factor * curves[expiry].Variance(k);
  if (!bumped) return variance;
  const double tanh = 1 - 2 / (Exp(2 * k / 0.1) + 1);
  const double volatility = std::sqrt(variance / years) + 0.01 * tanh;
  return volatility * volatility * years;
}

OptionPrice PriceOption(const Contracts& contracts,
                        const OptionContract& option, const VolSurface& surface,
                        double future, double vol_scale) {
  const double years = contracts.expiries()[option.expiry].years;
  const double strike = option.strike.units();
  const double variance =
      surface.Variance(option.expiry, years, Log(strike / future));
  return Black76(option.type, future, strike, variance * vol_scale * vol_scale,
                 years);
}

}  // namespace strikeline
