#include "maker/risk.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

#include "base/types.h"
#include "maker/order_state.h"
#include "pricing/black76.h"

namespace strikeline {
namespace {

bool IsTooLarge(double value, double limit, bool was_too_large) {
  constexpr double kShareToReturn = 0.8;
  return std::abs(value) > (was_too_large ? kShareToReturn * limit : limit);
}

}  // namespace

Exposure MeasureExposure(const OrderState& orders,
                         std::span<const OptionPrice> prices) {
  constexpr double kPointsPerUnit = 100;
  Exposure exposure{.delta = static_cast<double>(orders.position(kFutureId))};
  for (std::size_t i = 0; i < prices.size(); ++i) {
    const auto position =
        static_cast<double>(orders.position(static_cast<InstrumentId>(i + 1)));
    exposure.delta += position * prices[i].delta;
    exposure.vega += position * prices[i].vega / kPointsPerUnit;
  }
  return exposure;
}

void RiskLimits::Update(const Exposure& exposure) {
  exposure_ = exposure;
  delta_is_too_large_ =
      IsTooLarge(exposure.delta, max_delta_, delta_is_too_large_);
  vega_is_too_large_ = IsTooLarge(exposure.vega, max_vega_, vega_is_too_large_);
}

bool RiskLimits::Allows(Side side, const OptionPrice& option) const {
  const double sign = side == Side::kBid ? 1 : -1;
  if (delta_is_too_large_ && sign * option.delta * exposure_.delta >= 0)
    return false;
  return !vega_is_too_large_ || sign * option.vega * exposure_.vega < 0;
}

std::optional<Hedge> FindHedge(double delta, double band, Price best_bid,
                               Price best_ask) {
  constexpr double kMaxQty = 10'000;  // that the exchange accepts
  if (std::abs(delta) <= band) return std::nullopt;
  const double qty = std::floor(std::min(std::abs(delta), kMaxQty) + 0.5);
  constexpr std::int32_t kTick = TickOf(Product::kFuture);
  const bool sells = delta > 0;
  const std::int32_t price = sells ? std::max(best_bid.units() - kTick, kTick)
                                   : best_ask.units() + kTick;
  return Hedge{.side = sells ? Side::kAsk : Side::kBid,
               .price = Price(price),
               .qty = static_cast<Qty>(qty)};
}

}  // namespace strikeline
