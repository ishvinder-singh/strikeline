#include "pricing/vol_surface.h"

#include <cmath>
#include <cstddef>
#include <vector>

#include "base/math_functions.h"
#include "base/types.h"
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

void PriceAll(const Contracts& contracts, const VolSurface& surface,
              double future, std::vector<OptionPrice>& prices) {
  prices.clear();
  // Each call is followed by the put at the same strike.
  for (std::size_t i = 1; i <= contracts.option_count(); i += 2) {
    const OptionContract& option =
        contracts.option(static_cast<InstrumentId>(i));
    const double years = contracts.expiries()[option.expiry].years;
    const double strike = option.strike.units();
    const double variance =
        surface.Variance(option.expiry, years, Log(strike / future));
    const CallAndPut both = PriceBoth(future, strike, variance, years);
    prices.push_back(both.call);
    prices.push_back(both.put);
  }
}

}  // namespace strikeline
