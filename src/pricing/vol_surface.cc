#include "pricing/vol_surface.h"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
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
  const std::size_t count = contracts.strikes();
  std::array<double, kMaxStrikes> strikes = {};
  std::array<double, kMaxStrikes> ratios = {};
  std::array<double, kMaxStrikes> logs = {};
  std::array<double, kMaxStrikes> variances = {};
  for (std::size_t expiry = 0; expiry < contracts.expiries().size(); ++expiry) {
    const auto [years, step] = contracts.expiries()[expiry];
    const std::int32_t lowest = contracts.lowest_strike(expiry).units();
    for (std::size_t i = 0; i < count; ++i) {
      strikes[i] = lowest + static_cast<std::int32_t>(i) * step;
      ratios[i] = strikes[i] / future;
    }
    Log(std::span(ratios).first(count), std::span(logs).first(count));
    for (std::size_t i = 0; i < count; ++i)
      variances[i] = surface.Variance(expiry, years, logs[i]);
    PriceStrikes(future, std::span(strikes).first(count),
                 std::span(variances).first(count), years, prices);
  }
}

}  // namespace strikeline
