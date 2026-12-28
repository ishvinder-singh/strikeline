#include "maker/maker_config.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

#include "base/check.h"
#include "base/config.h"
#include "base/time.h"
#include "base/types.h"
#include "pricing/contracts.h"
#include "pricing/vol_surface.h"

namespace strikeline {
namespace {

// The place of `name` among `names`, which must contain it.
std::uint8_t NumberOf(std::string_view name,
                      std::span<const std::string_view> names) {
  const auto found = std::ranges::find(names, name);
  SL_CHECK(found != names.end());
  return static_cast<std::uint8_t>(found - names.begin());
}

}  // namespace

void AddMakerKeys(Config& config, MakerConfig& maker) {
  constexpr const char* kMaker = "maker";
  constexpr double kLarge = 1e12;
  config.AddChoice(kMaker, "policy", &maker.policy,
                   {kPolicyNames.begin(), kPolicyNames.end()});
  config.AddChoice(kMaker, "vol_source", &maker.vol_source,
                   {kVolSourceNames.begin(), kVolSourceNames.end()});
  config.AddRealList(kMaker, "fixed_vol", &maker.fixed_vol, 0.01, 3);

  config.AddTime(kMaker, "fit_interval", &maker.fit_interval, kMillisecond,
                 60 * kSecond);
  config.AddTime(kMaker, "settle_time", &maker.settle_time, 1, kSecond);
  config.AddTime(kMaker, "max_surface_age", &maker.max_surface_age, 1,
                 1'000 * kSecond);
  config.AddReal(kMaker, "max_option_spread", &maker.max_option_spread, 1,
                 1'000'000);

  config.AddReal(kMaker, "half_spread", &maker.half_spread, 1, 10'000);
  config.AddInteger(kMaker, "quote_size", &maker.quote_size, 1, 1'000);
  config.AddReal(kMaker, "skew", &maker.skew, 0, 100);
  config.AddInteger(kMaker, "requote_ticks", &maker.requote_ticks, 1, 100);
  config.AddReal(kMaker, "widen_factor", &maker.widen_factor, 1, 100);

  config.AddTime(kMaker, "jitter_allowance", &maker.jitter_allowance, 0,
                 kSecond);
  config.AddTime(kMaker, "throttle_backoff", &maker.throttle_backoff, 0,
                 kSecond);
  config.AddReal(kMaker, "pace_share", &maker.pace_share, 0, 1);
  config.AddTime(kMaker, "retry_delay", &maker.retry_delay, 0, kSecond);
  config.AddReal(kMaker, "hit_rate", &maker.hit_rate, 0, 1);
  config.AddReal(kMaker, "initial_edge_rate", &maker.initial_edge_rate, 0,
                 kLarge);

  config.AddChoice(kMaker, "gap_action", &maker.gap_action,
                   {kGapActionNames.begin(), kGapActionNames.end()});
  config.AddTime(kMaker, "gap_grace", &maker.gap_grace, 0, kSecond);
  config.AddInteger(kMaker, "silence_limit", &maker.silence_limit, 2, 1'000);
  config.AddInteger(kMaker, "max_future_spread", &maker.max_future_spread, 1,
                    1'000);

  config.AddTime(kMaker, "protection_window", &maker.protection_window, 0,
                 60 * kSecond);
  config.AddInteger(kMaker, "protection_volume", &maker.protection_volume, 1,
                    1'000'000);
  config.AddTime(kMaker, "protection_pause", &maker.protection_pause, 0,
                 60 * kSecond);

  config.AddInteger(kMaker, "max_position", &maker.max_position, 1, 1'000'000);
  config.AddReal(kMaker, "max_delta", &maker.max_delta, 0.001, kLarge);
  config.AddReal(kMaker, "max_vega", &maker.max_vega, 0.001, kLarge);
  config.AddReal(kMaker, "price_collar", &maker.price_collar, 1, kLarge);
  config.AddReal(kMaker, "hedge_band", &maker.hedge_band, 1, kLarge);
}

std::string CheckMakerConfig(const MakerConfig& maker,
                             const ExchangeRules& rules,
                             const Contracts& contracts) {
  const VolSource source = VolSourceOf(maker);
  if (source == VolSource::kFixed &&
      maker.fixed_vol.size() != contracts.expiries().size()) {
    return "fixed_vol needs one value for each expiry";
  }
  // At each strike, one of the two options is out of the money.
  if (source == VolSource::kFitted && contracts.strikes() < kFewestFitOptions) {
    return "vol_source: fitted needs at least " +
           std::to_string(kFewestFitOptions) + " strikes";
  }
  const std::uint32_t needed =
      KeepsAMessage(PolicyOf(maker)) ? MessagesForAll(rules, contracts) + 2 : 2;
  if (rules.throttle_limit < needed) {
    return "throttle_limit must be at least " + std::to_string(needed) +
           " for the policy " + maker.policy;
  }
  // The shift for the position moves a quote by up to half a spread more.
  const double widest =
      1.5 * maker.half_spread * maker.widen_factor + TickOf(Product::kOptions);
  // From the middle of the future's prices to the price of a hedge.
  const double hedge = (static_cast<double>(maker.max_future_spread) / 2 + 1) *
                       TickOf(Product::kFuture);
  if (maker.price_collar <= std::max(widest, hedge))
    return "price_collar must be above the maker's own distance from the value";
  return {};
}

Policy PolicyOf(const MakerConfig& maker) {
  return Policy{NumberOf(maker.policy, kPolicyNames)};
}

VolSource VolSourceOf(const MakerConfig& maker) {
  return VolSource{NumberOf(maker.vol_source, kVolSourceNames)};
}

GapAction GapActionOf(const MakerConfig& maker) {
  return GapAction{NumberOf(maker.gap_action, kGapActionNames)};
}

bool KeepsAMessage(Policy policy) {
  return policy == Policy::kReserveDelete || policy == Policy::kCostBased;
}

std::uint32_t MessagesForAll(const ExchangeRules& rules,
                             const Contracts& contracts) {
  return static_cast<std::uint32_t>(
      (contracts.option_count() + rules.max_quote_entries - 1) /
      rules.max_quote_entries);
}

VolSurface MakeFixedSurface(const MakerConfig& maker,
                            const Contracts& contracts) {
  VolSurface surface;
  for (std::size_t i = 0; i < contracts.expiries().size(); ++i) {
    const double vol = maker.fixed_vol[i];
    surface.curves[i] = {.a = vol * vol * contracts.expiries()[i].years,
                         .sigma = 0.1};
  }
  return surface;
}

}  // namespace strikeline
