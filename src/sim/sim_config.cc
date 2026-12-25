#include "sim/sim_config.h"

#include "base/config.h"
#include "base/time.h"
#include "world/world_config.h"

namespace strikeline {

void AddSimKeys(Config& config, SimConfig& sim) {
  constexpr const char* kSim = "sim";
  AddWorldKeys(config, sim.world);
  config.AddTime(kSim, "delay_line_a", &sim.delay_line_a, 0, kSecond);
  config.AddTime(kSim, "delay_line_b", &sim.delay_line_b, 0, kSecond);
  config.AddTime(kSim, "delay_tcp", &sim.delay_tcp, 0, kSecond);
  config.AddTime(kSim, "delay_jitter", &sim.delay_jitter, 0, kSecond);
  config.AddChoice(kSim, "profile", &sim.profile, {"calm", "lossy", "hostile"});
  config.AddPath(kSim, "faults_file", &sim.faults_file);
  config.AddPath(kSim, "journal", &sim.journal);
}

}  // namespace strikeline
