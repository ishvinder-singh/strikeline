#ifndef STRIKELINE_WORLD_WORLD_CONFIG_H_
#define STRIKELINE_WORLD_WORLD_CONFIG_H_

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "base/config.h"
#include "base/time.h"
#include "exchange/exchange_config.h"
#include "pricing/contracts.h"
#include "pricing/vol_surface.h"

namespace strikeline {

// The participants of the exchange. After these come the background quoters,
// then the snipers, see FirstSniper().
inline constexpr ParticipantId kMaker = 1;  // the only one that logs on
inline constexpr ParticipantId kTakers = 2;
inline constexpr ParticipantId kFirstQuoter = 3;

// The sections [world] and [exchange] of a configuration file. Prices are in
// price units and rates per second.
struct WorldConfig {
  // Contracts
  std::vector<double> expiry_days = {30, 90, 180};
  // a, b, rho, m, sigma for each expiry; the rest is not used. The fourth suits
  // 270 days. With the variance of the third, a fit of both could hardly pass
  // the check for calendar arbitrage.
  std::array<std::vector<double>, kMaxExpiries> surfaces = {
      {{0.00223693, 0.00426082, -0.55, 0, 0.10},
       {0.00747715, 0.00890137, -0.50, 0, 0.16},
       {0.01647123, 0.01479452, -0.45, 0, 0.22},
       {0.02470685, 0.02219178, -0.45, 0, 0.22}}};
  std::vector<double> strike_steps = {2'500, 5'000, 7'500};
  std::int64_t strikes = 33;

  // The future
  std::int64_t start_price = 500'025;
  double move_rate = 10;
  // Standard deviation. 3% of the moves are four times as large.
  double move_size = 50;
  std::string moves_file;

  // The hidden volatility surface
  std::string surface_shape = "svi";
  double surface_sd = 0.02;
  TimeNs surface_half_life = 30 * kSecond;

  // Traders
  std::string trades_file;
  std::int64_t quoters = 2;
  double quoter_half_spread = 120;
  std::int64_t quoter_qty = 20;
  double quoter_noise = 0.0025;
  double taker_rate = 40;
  std::int64_t taker_max_qty = 5;
  double taker_max_cost = 200;
  std::int64_t snipers = 1;
  TimeNs sniper_latency = 40 * kMicrosecond;
  std::int64_t sniper_limit = 500;

  TimeNs duration = 60 * kSecond;
  std::int64_t seed = 1;

  // The exchange
  std::int64_t throttle_limit = 25;
  TimeNs throttle_window = kSecond;
  std::int64_t reject_limit = 100;
  std::int64_t max_quote_entries = 20;
  TimeNs deferral = 0;
  TimeNs exchange_cost = 500;
  TimeNs heartbeat_interval = kMillisecond;
  TimeNs snapshot_interval_future = 5 * kMillisecond;
  TimeNs snapshot_interval_options = 50 * kMillisecond;
};

// `world` must outlive `config`.
void AddWorldKeys(Config& config, WorldConfig& world);

// What the ranges of the single keys do not cover. Returns the first error, or
// an empty string. The functions below need a configuration without errors.
[[nodiscard]] std::string CheckWorldConfig(const WorldConfig& world);

[[nodiscard]] Contracts MakeContracts(const WorldConfig& world);
[[nodiscard]] VolSurface MakeSurface(const WorldConfig& world);
[[nodiscard]] ExchangeConfig MakeExchangeConfig(const WorldConfig& world);
[[nodiscard]] ParticipantId FirstSniper(const WorldConfig& world);

inline constexpr double kLowestSurfaceFactor = 0.85;
inline constexpr double kHighestSurfaceFactor = 1.15;

}  // namespace strikeline

#endif  // STRIKELINE_WORLD_WORLD_CONFIG_H_
