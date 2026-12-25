#include "pricing/black76.h"

#include <cmath>

#include "base/check.h"
#include "base/math_functions.h"
#include "pricing/contracts.h"

namespace strikeline {

OptionPrice Black76(OptionType type, double future, double strike,
                    double variance, double years) {
  SL_DCHECK(future > 0 && strike > 0 && variance > 0 && years > 0);
  const double deviation = std::sqrt(variance);
  const double d1 = (Log(future / strike) + variance / 2) / deviation;
  const double d2 = d1 - deviation;
  const double density = NormPdf(d1);
  OptionPrice price{.value = future * NormCdf(d1) - strike * NormCdf(d2),
                    .delta = NormCdf(d1),
                    .gamma = density / (future * deviation),
                    .vega = future * density * std::sqrt(years)};
  if (type == OptionType::kPut) {
    price.value += strike - future;
    price.delta -= 1;
  }
  return price;
}

}  // namespace strikeline
