#include "sim/sim_config.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

#include "base/config.h"
#include "base/random.h"
#include "base/time.h"
#include "maker/maker_config.h"
#include "world/world_config.h"

namespace strikeline {

void AddSimKeys(Config& config, SimConfig& sim) {
  constexpr const char* kSim = "sim";
  AddWorldKeys(config, sim.world);
  AddMakerKeys(config, sim.maker);
  config.AddTime(kSim, "delay_line_a", &sim.delay_line_a, 0, kSecond);
  config.AddTime(kSim, "delay_line_b", &sim.delay_line_b, 0, kSecond);
  config.AddTime(kSim, "delay_tcp", &sim.delay_tcp, 0, kSecond);
  config.AddTime(kSim, "delay_jitter", &sim.delay_jitter, 0, kSecond);
  config.AddTime(kSim, "cost_event", &sim.cost_event, 0, 100 * kMillisecond);
  config.AddTime(kSim, "cost_reprice", &sim.cost_reprice, 0,
                 100 * kMillisecond);
  config.AddTime(kSim, "cost_message", &sim.cost_message, 0,
                 100 * kMillisecond);
  config.AddTime(kSim, "fit_cost", &sim.fit_cost, 0, 100 * kMillisecond);
  config.AddChoice(kSim, "profile", &sim.profile, {"calm", "lossy", "hostile"});
  config.AddPath(kSim, "faults_file", &sim.faults_file);
  config.AddPath(kSim, "journal", &sim.journal);
}

std::string CheckSimConfig(const SimConfig& sim) {
  std::string error = CheckWorldConfig(sim.world);
  if (!error.empty()) return error;
  return CheckMakerConfig(sim.maker, MakeExchangeRules(sim.world),
                          MakeContracts(sim.world));
}

void DrawSettings(std::uint64_t seed, SimConfig& sim) {
  constexpr std::uint32_t kSettingNumbers = 102;  // a component of Random
  Random random(seed, kSettingNumbers, 0);
  // The same number of draws for every seed.
  const auto draw = [&random](std::int64_t low, std::int64_t high) {
    return low + random.Index(high - low + 1);
  };
  constexpr std::array kPolicies = {"batch", "worst_first", "delete_requote",
                                    "reserve_delete", "cost_based"};
  constexpr std::array kGapActions = {"keep", "widen", "delete"};
  WorldConfig& world = sim.world;
  MakerConfig& maker = sim.maker;
  maker.policy = kPolicies.at(static_cast<std::size_t>(draw(0, 4)));
  maker.gap_action = kGapActions.at(static_cast<std::size_t>(draw(0, 2)));
  maker.max_position = draw(10, 100);
  world.move_rate *= static_cast<double>(draw(1, 20)) / 10;
  world.max_quote_entries = draw(10, 64);
  const std::int64_t messages_for_all =
      MessagesForAll(MakeExchangeRules(world), MakeContracts(world));
  world.throttle_limit =
      draw(messages_for_all + 2,
           std::max(messages_for_all + 2, 8 * world.throttle_limit));
  // Without an allowance, some messages come too early for the exchange.
  if (draw(1, 4) == 1) maker.jitter_allowance = 0;
  const bool defers = draw(0, 1) == 1;
  const TimeNs deferral = draw(1, 1'000) * kMicrosecond;
  world.deferral = defers ? deferral : 0;
  const bool is_protected = draw(0, 1) == 1;
  const TimeNs protection_window = draw(10, 1'000) * kMillisecond;
  maker.protection_window = is_protected ? protection_window : 0;
  maker.protection_volume = draw(10, 100);
  sim.delay_line_a = draw(1, 100) * kMicrosecond;
  sim.delay_line_b = draw(1, 100) * kMicrosecond;
  sim.delay_tcp = draw(1, 100) * kMicrosecond;
  // Then it quotes at once after a restart, before it knows all its fills.
  const bool knows_volatility = draw(0, 1) == 1;
  if (knows_volatility && maker.vol_source == "fitted")
    maker.vol_source = "true";
}

ExchangeRules MakeExchangeRules(const WorldConfig& world) {
  return {
      .participant = kMaker,
      .throttle_limit = static_cast<std::uint32_t>(world.throttle_limit),
      .throttle_window = world.throttle_window,
      .max_quote_entries = static_cast<std::size_t>(world.max_quote_entries),
      .heartbeat_interval = world.heartbeat_interval};
}

}  // namespace strikeline
