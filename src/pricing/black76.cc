#include "pricing/black76.h"

#include <cmath>

#include "base/check.h"
#include "base/math_functions.h"
#include "pricing/contracts.h"

namespace strikeline {

CallAndPut PriceBoth(double future, double strike, double variance,
                     double years) {
  SL_DCHECK(future > 0 && strike > 0 && variance > 0 && years > 0);
  const double deviation = std::sqrt(variance);
  const double d1 = (Log(future / strike) + variance / 2) / deviation;
  const double d2 = d1 - deviation;
  const double density = NormPdf(d1);
  const double delta = NormCdf(d1);
  const OptionPrice call{.value = future * delta - strike * NormCdf(d2),
                         .delta = delta,
                         .gamma = density / (future * deviation),
                         .vega = future * density * std::sqrt(years)};
  OptionPrice put = call;
  put.value += strike - future;
  put.delta -= 1;
  return {.call = call, .put = put};
}

OptionPrice Black76(OptionType type, double future, double strike,
                    double variance, double years) {
  const CallAndPut both = PriceBoth(future, strike, variance, years);
  return type == OptionType::kCall ? both.call : both.put;
}

}  // namespace strikeline
