#ifndef STRIKELINE_PRICING_VOL_SURFACE_H_
#define STRIKELINE_PRICING_VOL_SURFACE_H_

#include <array>
#include <cstddef>
#include <vector>

#include "pricing/black76.h"
#include "pricing/contracts.h"
#include "pricing/svi.h"

namespace strikeline {

// The volatility of every option.
struct VolSurface {
  std::array<SviCurve, kMaxExpiries> curves = {};
  double factor = 1;  // multiplies the variance of all curves
  // Adds 0.01 * tanh(k / 0.1) to the volatility, a shape that no SVI curve has.
  bool bumped = false;

  bool operator==(const VolSurface&) const = default;
  [[nodiscard]] double Variance(std::size_t expiry, double years,
                                double k) const;
};

// The value of an option when the volatility of the surface is multiplied by
// `vol_scale`.
OptionPrice PriceOption(const Contracts& contracts,
                        const OptionContract& option, const VolSurface& surface,
                        double future, double vol_scale = 1);

// The same for all options, in the order of their IDs.
void PriceAll(const Contracts& contracts, const VolSurface& surface,
              double future, std::vector<OptionPrice>& prices);

}  // namespace strikeline

#endif  // STRIKELINE_PRICING_VOL_SURFACE_H_
