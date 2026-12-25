#include "pricing/contracts.h"

#include <cstddef>
#include <cstdint>
#include <span>

#include "base/check.h"
#include "base/types.h"

namespace strikeline {

Contracts::Contracts(std::span<const Expiry> expiries, std::size_t strikes,
                     Price centre)
    : expiries_(expiries.begin(), expiries.end()), strikes_(strikes) {
  SL_CHECK(!expiries.empty() && expiries.size() <= kMaxExpiries);
  SL_CHECK(strikes % 2 == 1 && strikes <= kMaxStrikes);
  const auto half = static_cast<std::int32_t>(strikes / 2);
  options_.reserve(expiries.size() * strikes * 2);
  for (std::size_t expiry = 0; expiry < expiries.size(); ++expiry) {
    const std::int32_t step = expiries[expiry].strike_step;
    for (std::int32_t i = -half; i <= half; ++i) {
      const Price strike(centre.units() + i * step);
      for (const OptionType type : {OptionType::kCall, OptionType::kPut})
        options_.push_back({.strike = strike, .expiry = expiry, .type = type});
    }
    SL_CHECK(step > 0 && lowest_strike(expiry).units() > 0);
  }
}

Price Contracts::lowest_strike(std::size_t expiry) const {
  return options_[expiry * strikes_ * 2].strike;
}

Price Contracts::highest_strike(std::size_t expiry) const {
  return options_[(expiry + 1) * strikes_ * 2 - 1].strike;
}

}  // namespace strikeline
