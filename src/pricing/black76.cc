#include "pricing/black76.h"

#include <array>
#include <cmath>
#include <cstddef>
#include <span>
#include <vector>

#include "base/check.h"
#include "base/math_functions.h"
#include "pricing/contracts.h"

namespace strikeline {
namespace {

// `density` is NormPdf(d1), `delta` NormCdf(d1) and `chance` NormCdf(d2).
CallAndPut Combine(double future, double strike, double deviation,
                   double root_years, double density, double delta,
                   double chance) {
  const OptionPrice call{.value = future * delta - strike * chance,
                         .delta = delta,
                         .gamma = density / (future * deviation),
                         .vega = future * density * root_years};
  OptionPrice put = call;
  put.value += strike - future;
  put.delta -= 1;
  return {.call = call, .put = put};
}

}  // namespace

CallAndPut PriceBoth(double future, double strike, double variance,
                     double years) {
  SL_DCHECK(future > 0 && strike > 0 && variance > 0 && years > 0);
  const double deviation = std::sqrt(variance);
  const double d1 = (Log(future / strike) + variance / 2) / deviation;
  return Combine(future, strike, deviation, std::sqrt(years), NormPdf(d1),
                 NormCdf(d1), NormCdf(d1 - deviation));
}

void PriceStrikes(double future, std::span<const double> strikes,
                  std::span<const double> variances, double years,
                  std::vector<OptionPrice>& prices) {
  const std::size_t count = strikes.size();
  SL_CHECK(count <= kMaxStrikes && variances.size() == count);
  using Values = std::array<double, kMaxStrikes>;
  const auto used = [count](Values& values) {
    return std::span(values).first(count);
  };
  Values ratios;
  Values logs;
  Values deviations;
  Values d1;
  Values d2;
  Values densities;
  Values deltas;
  Values chances;
  for (std::size_t i = 0; i < count; ++i) ratios[i] = future / strikes[i];
  Log(used(ratios), used(logs));
  for (std::size_t i = 0; i < count; ++i) {
    deviations[i] = std::sqrt(variances[i]);
    d1[i] = (logs[i] + variances[i] / 2) / deviations[i];
    d2[i] = d1[i] - deviations[i];
  }
  NormPdf(used(d1), used(densities));
  NormCdf(used(d1), used(deltas));
  NormCdf(used(d2), used(chances));
  const double root_years = std::sqrt(years);
  for (std::size_t i = 0; i < count; ++i) {
    const CallAndPut both =
        Combine(future, strikes[i], deviations[i], root_years, densities[i],
                deltas[i], chances[i]);
    prices.push_back(both.call);
    prices.push_back(both.put);
  }
}

OptionPrice Black76(OptionType type, double future, double strike,
                    double variance, double years) {
  const CallAndPut both = PriceBoth(future, strike, variance, years);
  return type == OptionType::kCall ? both.call : both.put;
}

}  // namespace strikeline
