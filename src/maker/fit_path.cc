#include "maker/fit_path.h"

#include <cstddef>
#include <optional>

#include "base/math_functions.h"
#include "base/time.h"
#include "base/types.h"
#include "feed/feed_handler.h"
#include "journal/records.h"
#include "maker/fit_inputs.h"
#include "maker/maker_config.h"
#include "maker/path_messages.h"
#include "pricing/contracts.h"
#include "pricing/svi.h"
#include "pricing/svi_fit.h"

namespace strikeline {

FitPath::FitPath(const MakerConfig& config, const ExchangeRules& rules,
                 const Contracts& contracts, TimeNs now)
    : contracts_(contracts),
      interval_(config.fit_interval),
      max_age_(config.max_surface_age),
      feed_({.channel = Product::kOptions,
             .option_count = contracts.option_count(),
             .silence_limit = config.silence_limit * rules.heartbeat_interval},
            now),
      ages_(config.settle_time),
      inputs_(contracts, config.max_option_spread),
      // In a simulation, other things happen at the beginning of an interval.
      next_round_(VolSourceOf(config) == VolSource::kFitted
                      ? now + config.fit_interval * 35 / 100
                      : kNever) {}

void FitPath::OnOwnOrders(const OwnOrders& orders) {
  if (orders.empty()) return;
  own_orders_.Add(orders);
  if (orders.first <= last_settled_) CountDoubt();
}

bool FitPath::ShouldRetry(std::size_t expiry) const {
  const FitInputs::Expiry& inputs = inputs_.expiry(expiry);
  return inputs.points.size() < kFewestFitOptions && inputs.unsettled != 0 &&
         retries_ < kMaxRetries;
}

FitOutcome FitPath::FitExpiry(TimeNs now, std::size_t expiry, double& error) {
  const auto& points = inputs_.expiry(expiry).points;
  if (points.size() < kFewestFitOptions) return FitOutcome::kTooFewOptions;
  SviCurve& curve = update_.surface.curves[expiry];
  const SviFit fit =
      FitSvi(points, has_curve_[expiry] ? std::optional(curve) : std::nullopt);
  error = fit.error;
  const FitOutcome outcome = Judge(fit.curve, expiry);
  if (outcome == FitOutcome::kAccepted) {
    curve = fit.curve;
    has_curve_[expiry] = true;
    update_.good_until[expiry] = now + max_age_;
  }
  return outcome;
}

FitOutcome FitPath::Judge(const SviCurve& curve, std::size_t expiry) const {
  constexpr double kMargin = 0.1;  // beyond the outer strikes
  const auto& curves = update_.surface.curves;
  const double future = inputs_.expiry(expiry).future;
  const auto k_of = [future](Price strike) {
    return Log(strike.units() / future);
  };
  const double low = k_of(contracts_.lowest_strike(expiry)) - kMargin;
  const double high = k_of(contracts_.highest_strike(expiry)) + kMargin;
  if (!HasNoButterflyArbitrage(curve, low, high))
    return FitOutcome::kButterflyArbitrage;
  const bool fits_earlier =
      expiry == 0 || !has_curve_[expiry - 1] ||
      HasNoCalendarArbitrage(curves[expiry - 1], curve, low, high);
  const bool fits_later =
      expiry + 1 == contracts_.expiries().size() || !has_curve_[expiry + 1] ||
      HasNoCalendarArbitrage(curve, curves[expiry + 1], low, high);
  if (!fits_earlier || !fits_later) return FitOutcome::kCalendarArbitrage;
  return FitOutcome::kAccepted;
}

}  // namespace strikeline
