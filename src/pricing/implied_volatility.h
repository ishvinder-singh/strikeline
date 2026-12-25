#ifndef STRIKELINE_PRICING_IMPLIED_VOLATILITY_H_
#define STRIKELINE_PRICING_IMPLIED_VOLATILITY_H_

#include <optional>

#include "pricing/contracts.h"

namespace strikeline {

// The volatility at which Black76 gives `value`, or nothing if that is not
// between 0.001 and 5.
std::optional<double> ImpliedVolatility(OptionType type, double future,
                                        double strike, double years,
                                        double value);

}  // namespace strikeline

#endif  // STRIKELINE_PRICING_IMPLIED_VOLATILITY_H_
