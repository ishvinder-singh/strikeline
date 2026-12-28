#include "world/world_config.h"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

#include "base/config.h"
#include "base/math_functions.h"
#include "base/time.h"
#include "base/types.h"
#include "exchange/exchange_config.h"
#include "pricing/contracts.h"
#include "pricing/svi.h"
#include "pricing/vol_surface.h"
#include "protocol/order_messages.h"

namespace strikeline {
namespace {

// The strike in the middle: the step of the first expiry decides, because its
// strikes are closest together.
std::int32_t CentreStrike(const WorldConfig& world) {
  const auto step = static_cast<std::int64_t>(world.strike_steps.front());
  return static_cast<std::int32_t>((world.start_price + step / 2) / step *
                                   step);
}

// From the middle to the outer strikes of an expiry.
double HalfWidth(const WorldConfig& world, double strike_step) {
  const std::int64_t steps = world.strikes / 2;
  return static_cast<double>(steps) * strike_step;
}

SviCurve ToCurve(const std::vector<double>& values) {
  return {.a = values[0],
          .b = values[1],
          .rho = values[2],
          .m = values[3],
          .sigma = values[4]};
}

std::string CheckContracts(const WorldConfig& world) {
  const std::size_t count = world.expiry_days.size();
  if (count > kMaxExpiries)
    return "expiry_days: at most " + std::to_string(kMaxExpiries);
  for (std::size_t i = 1; i < count; ++i) {
    if (world.expiry_days[i] <= world.expiry_days[i - 1])
      return "expiry_days must ascend";
  }
  if (world.strike_steps.size() != count)
    return "strike_step needs one value for each expiry";
  if (world.strikes % 2 == 0) return "strikes must be odd";
  for (const double step : world.strike_steps) {
    if (std::floor(step / TickOf(Product::kOptions)) *
            TickOf(Product::kOptions) !=
        step) {
      return "strike_step must be a multiple of the option tick";
    }
  }
  for (const double step : world.strike_steps) {
    if (CentreStrike(world) <= HalfWidth(world, step))
      return "strike_step: the lowest strike must be above 0";
  }
  return {};
}

std::string CheckSurface(const WorldConfig& world) {
  constexpr double kMargin = 0.1;  // beyond the outer strikes
  const std::size_t count = world.expiry_days.size();
  for (std::size_t i = 0; i < count; ++i) {
    const std::string name = "surface_" + std::to_string(i + 1);
    const std::vector<double>& values = world.surfaces[i];
    if (values.size() != 5) return name + " needs five values";
    const SviCurve curve = ToCurve(values);
    if (curve.sigma <= 0) return name + ": sigma must be above 0";

    const auto centre = static_cast<double>(CentreStrike(world));
    const double half = HalfWidth(world, world.strike_steps[i]);
    const auto start = static_cast<double>(world.start_price);
    const double low = Log((centre - half) / start) - kMargin;
    const double high = Log((centre + half) / start) + kMargin;
    for (const double factor :
         {kLowestSurfaceFactor, 1.0, kHighestSurfaceFactor}) {
      if (!HasNoButterflyArbitrage(Scale(curve, factor), low, high))
        return name + " allows butterfly arbitrage";
    }
    if (i > 0 && !HasNoCalendarArbitrage(ToCurve(world.surfaces[i - 1]), curve,
                                         low, high)) {
      return name + " allows calendar arbitrage";
    }
  }
  return {};
}

}  // namespace

void AddWorldKeys(Config& config, WorldConfig& world) {
  constexpr const char* kWorld = "world";
  constexpr double kMaxPrice = 100'000'000;
  constexpr double kMaxStep = 10'000'000;
  config.AddRealList(kWorld, "expiry_days", &world.expiry_days, 1, 1'000);
  for (std::size_t i = 0; i < world.surfaces.size(); ++i) {
    config.AddRealList(kWorld, "surface_" + std::to_string(i + 1),
                       &world.surfaces[i], -10, 10);
  }
  config.AddRealList(kWorld, "strike_step", &world.strike_steps,
                     TickOf(Product::kOptions), kMaxStep);
  config.AddInteger(kWorld, "strikes", &world.strikes, 1, kMaxStrikes);
  config.AddInteger(kWorld, "start_price", &world.start_price, 75,
                    static_cast<std::int64_t>(kMaxPrice));
  config.AddReal(kWorld, "move_rate", &world.move_rate, 0, 1'000);
  config.AddReal(kWorld, "move_size", &world.move_size, 0, 10'000);
  config.AddPath(kWorld, "moves_file", &world.moves_file);
  config.AddPath(kWorld, "trades_file", &world.trades_file);
  config.AddChoice(kWorld, "surface_shape", &world.surface_shape,
                   {"svi", "bumped"});
  config.AddReal(kWorld, "surface_sd", &world.surface_sd, 0, 0.05);
  config.AddTime(kWorld, "surface_half_life", &world.surface_half_life,
                 kMillisecond, 1'000'000 * kSecond);
  config.AddInteger(kWorld, "quoters", &world.quoters, 0, 4);
  config.AddReal(kWorld, "quoter_half_spread", &world.quoter_half_spread, 10,
                 1'000);
  config.AddInteger(kWorld, "quoter_qty", &world.quoter_qty, 1, 1'000);
  config.AddReal(kWorld, "quoter_noise", &world.quoter_noise, 0, 0.05);
  config.AddReal(kWorld, "taker_rate", &world.taker_rate, 0, 10'000);
  config.AddInteger(kWorld, "taker_max_qty", &world.taker_max_qty, 1, 100);
  config.AddReal(kWorld, "taker_max_cost", &world.taker_max_cost, 0, 10'000);
  config.AddInteger(kWorld, "snipers", &world.snipers, 0, 8);
  config.AddTime(kWorld, "sniper_latency", &world.sniper_latency, 0,
                 10 * kMillisecond);
  config.AddInteger(kWorld, "sniper_limit", &world.sniper_limit, 1, 100'000);
  config.AddTime(kWorld, "duration", &world.duration, 1, 1'000'000 * kSecond);
  config.AddInteger(kWorld, "seed", &world.seed,
                    std::numeric_limits<std::int64_t>::min(),
                    std::numeric_limits<std::int64_t>::max());

  constexpr const char* kExchange = "exchange";
  config.AddInteger(kExchange, "throttle_limit", &world.throttle_limit, 1,
                    100'000);
  config.AddTime(kExchange, "throttle_window", &world.throttle_window,
                 kMillisecond, 10 * kSecond);
  config.AddInteger(kExchange, "reject_limit", &world.reject_limit, 1,
                    1'000'000);
  config.AddInteger(kExchange, "max_quote_entries", &world.max_quote_entries, 1,
                    kMaxQuoteEntries);
  config.AddTime(kExchange, "deferral", &world.deferral, 0, 100 * kMillisecond);
  config.AddTime(kExchange, "exchange_cost", &world.exchange_cost, 0,
                 kMillisecond);
  config.AddTime(kExchange, "heartbeat_interval", &world.heartbeat_interval,
                 100 * kMicrosecond, kSecond);
  config.AddTime(kExchange, "snapshot_interval_fut",
                 &world.snapshot_interval_future, 0, 10 * kSecond);
  config.AddTime(kExchange, "snapshot_interval_opt",
                 &world.snapshot_interval_options, 0, 10 * kSecond);
}

std::string CheckWorldConfig(const WorldConfig& world) {
  constexpr std::int32_t kHalfTick = TickOf(Product::kFuture) / 2;
  if (world.start_price % TickOf(Product::kFuture) != kHalfTick)
    return "start_price must lie in the middle between two ticks";
  for (const TimeNs interval :
       {world.snapshot_interval_future, world.snapshot_interval_options}) {
    if (interval != 0 && interval < kMillisecond)
      return "a snapshot interval must be 0 or at least 1ms";
  }
  std::string error = CheckContracts(world);
  if (error.empty()) error = CheckSurface(world);
  return error;
}

Contracts MakeContracts(const WorldConfig& world) {
  std::vector<Contracts::Expiry> expiries;
  expiries.reserve(world.expiry_days.size());
  for (std::size_t i = 0; i < world.expiry_days.size(); ++i) {
    expiries.push_back(
        {.years = world.expiry_days[i] / 365,
         .strike_step = static_cast<std::int32_t>(world.strike_steps[i])});
  }
  return {expiries, static_cast<std::size_t>(world.strikes),
          Price(CentreStrike(world))};
}

VolSurface MakeSurface(const WorldConfig& world) {
  VolSurface surface{.bumped = world.surface_shape == "bumped"};
  for (std::size_t i = 0; i < world.expiry_days.size(); ++i)
    surface.curves[i] = ToCurve(world.surfaces[i]);
  return surface;
}

ExchangeConfig MakeExchangeConfig(const WorldConfig& world) {
  ExchangeConfig config;
  config.option_count =
      world.expiry_days.size() * static_cast<std::size_t>(world.strikes) * 2;
  config.throttle_window = world.throttle_window;
  config.reject_limit = static_cast<std::uint32_t>(world.reject_limit);
  config.max_quote_entries =
      static_cast<std::uint16_t>(world.max_quote_entries);
  config.deferral = world.deferral;
  config.heartbeat_interval = world.heartbeat_interval;
  config.snapshot_interval_future = world.snapshot_interval_future;
  config.snapshot_interval_options = world.snapshot_interval_options;
  config.participants.resize(kFirstQuoter);
  config.participants[kMaker] = {
      .message_limit = static_cast<std::uint32_t>(world.throttle_limit),
      .may_quote = true,
      .may_log_on = true};
  config.participants.insert(config.participants.end(),
                             static_cast<std::size_t>(world.quoters),
                             {.may_quote = true});
  config.participants.insert(
      config.participants.end(), static_cast<std::size_t>(world.snipers),
      {.message_limit = static_cast<std::uint32_t>(world.sniper_limit)});
  return config;
}

ParticipantId FirstSniper(const WorldConfig& world) {
  return static_cast<ParticipantId>(kFirstQuoter + world.quoters);
}

}  // namespace strikeline
