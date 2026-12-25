#include "sim/sim_config.h"

#include <cstddef>
#include <cstdint>
#include <string>

#include "base/config.h"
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

ExchangeRules MakeExchangeRules(const WorldConfig& world) {
  return {
      .participant = kMaker,
      .throttle_limit = static_cast<std::uint32_t>(world.throttle_limit),
      .throttle_window = world.throttle_window,
      .max_quote_entries = static_cast<std::size_t>(world.max_quote_entries),
      .heartbeat_interval = world.heartbeat_interval};
}

}  // namespace strikeline
