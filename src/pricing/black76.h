#ifndef STRIKELINE_PRICING_BLACK76_H_
#define STRIKELINE_PRICING_BLACK76_H_

#include <span>
#include <vector>

#include "pricing/contracts.h"

namespace strikeline {

struct OptionPrice {
  double value = 0;
  // How the value changes with the future's price, delta with that price, and
  // the value with volatility (per 1.00, not per percentage point).
  double delta = 0;
  double gamma = 0;
  double vega = 0;
};

// Black's formula of 1976 for a European option on a future, with interest rate
// 0. `variance` is the square of the volatility times the time to expiry.
// Every argument must be above 0. Prices and the result have the same unit.
OptionPrice Black76(OptionType type, double future, double strike,
                    double variance, double years);

// The same for both options at one strike, which share most of the work.
struct CallAndPut {
  OptionPrice call;
  OptionPrice put;
};
CallAndPut PriceBoth(double future, double strike, double variance,
                     double years);

// The same for up to kMaxStrikes strikes of one expiry, with the same bits.
// Adds the call and the put at each of them to `prices`.
void PriceStrikes(double future, std::span<const double> strikes,
                  std::span<const double> variances, double years,
                  std::vector<OptionPrice>& prices);

}  // namespace strikeline

#endif  // STRIKELINE_PRICING_BLACK76_H_
