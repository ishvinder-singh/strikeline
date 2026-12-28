#ifndef STRIKELINE_MAKER_MAKER_CONFIG_H_
#define STRIKELINE_MAKER_MAKER_CONFIG_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "base/config.h"
#include "base/time.h"
#include "pricing/contracts.h"
#include "pricing/vol_surface.h"

namespace strikeline {

// How the market maker spends the messages that the exchange allows it. The
// order is that of the journal.
enum class Policy : std::uint8_t {
  kBatch,          // everything, in the order of the instruments
  kWorstFirst,     // the quotes that lose the most first
  kDeleteRequote,  // deletes all quotes as soon as one loses money
  kReserveDelete,  // deletes all if it cannot replace the losing quotes in time
  kCostBased,      // deletes all if that costs less than the losing quotes
};
inline constexpr std::array<std::string_view, 5> kPolicyNames = {
    "batch", "worst_first", "delete_requote", "reserve_delete", "cost_based"};

// Where the market maker's volatility comes from.
enum class VolSource : std::uint8_t {
  kFixed,   // the configuration
  kTrue,    // the simulated world
  kFitted,  // the prices of the options
};
inline constexpr std::array<std::string_view, 3> kVolSourceNames = {
    "fixed", "true", "fitted"};

// What the maker does with its quotes while the feed has a gap.
enum class GapAction : std::uint8_t { kKeep, kWiden, kDelete };
inline constexpr std::array<std::string_view, 3> kGapActionNames = {
    "keep", "widen", "delete"};

// A fit needs at least so many options of an expiry.
inline constexpr std::size_t kFewestFitOptions = 5;

// The section [maker] of a configuration file. Prices are in price units.
struct MakerConfig {
  std::string policy = "reserve_delete";

  // Volatility
  std::string vol_source = "fitted";
  std::vector<double> fixed_vol = {0.18, 0.19, 0.20};  // one per expiry
  TimeNs fit_interval = 100 * kMillisecond;
  // Younger orders do not count, because they may be the market maker's own.
  TimeNs settle_time = 5 * kMillisecond;
  // After this time without a new curve, the quotes of an expiry are wider.
  TimeNs max_surface_age = 2 * kSecond;
  // The prices of an option whose bid and ask are further apart do not count.
  double max_option_spread = 600;

  // Quotes
  double half_spread = 60;
  std::int64_t quote_size = 10;
  double skew = 0.05;  // per unit of delta
  std::int64_t requote_ticks = 2;
  double widen_factor = 3;

  // Messages
  TimeNs jitter_allowance = 2 * kMillisecond;
  TimeNs throttle_backoff = 50 * kMillisecond;
  double pace_share = 0.5;
  TimeNs retry_delay = 10 * kMillisecond;
  double hit_rate = 1;
  double initial_edge_rate = 7'500;  // price units per second

  // The feed
  std::string gap_action = "delete";
  TimeNs gap_grace = 200 * kMicrosecond;
  std::int64_t silence_limit = 5;      // heartbeat intervals
  std::int64_t max_future_spread = 4;  // ticks

  // The exchange's protection. A window of 0 switches it off.
  TimeNs protection_window = 0;
  std::int64_t protection_volume = 50;
  TimeNs protection_pause = 100 * kMillisecond;

  // Risk
  std::int64_t max_position = 100;
  double max_delta = 500;
  double max_vega = 200'000;  // price units per volatility point
  double price_collar = 500;
  double hedge_band = 25;  // units of delta
};

// What the exchange prescribes.
struct ExchangeRules {
  std::uint32_t participant = 0;  // the number of the market maker
  std::uint32_t throttle_limit = 0;
  TimeNs throttle_window = 0;
  std::size_t max_quote_entries = 0;
  TimeNs heartbeat_interval = 0;  // of the feed
};

// `maker` must outlive `config`.
void AddMakerKeys(Config& config, MakerConfig& maker);

// What the ranges of the single keys do not cover. Returns the first error, or
// an empty string.
[[nodiscard]] std::string CheckMakerConfig(const MakerConfig& maker,
                                           const ExchangeRules& rules,
                                           const Contracts& contracts);

// `maker` must come from a configuration that was read without an error.
[[nodiscard]] Policy PolicyOf(const MakerConfig& maker);
[[nodiscard]] VolSource VolSourceOf(const MakerConfig& maker);
[[nodiscard]] GapAction GapActionOf(const MakerConfig& maker);
// Whether the policy never uses the last message for quotes, so that it can
// always delete them.
[[nodiscard]] bool KeepsAMessage(Policy policy);
// The number of messages that replace all quotes.
[[nodiscard]] std::uint32_t MessagesForAll(const ExchangeRules& rules,
                                           const Contracts& contracts);

// The same volatility for all options of an expiry, as in `fixed_vol`.
[[nodiscard]] VolSurface MakeFixedSurface(const MakerConfig& maker,
                                          const Contracts& contracts);

}  // namespace strikeline

#endif  // STRIKELINE_MAKER_MAKER_CONFIG_H_
