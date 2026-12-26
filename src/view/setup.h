#ifndef STRIKELINE_VIEW_SETUP_H_
#define STRIKELINE_VIEW_SETUP_H_

#include <array>
#include <string>
#include <vector>

namespace strikeline {

// What the user can choose for a simulation of 10 s. The rest has the default
// values. A field that makes no sense is reported by whoever reads the
// settings.
struct SimSetup {
  int seed = 1;
  const char* policy = "reserve_delete";
  int message_limit = 25;        // of the market maker, per second
  int sniper_latency = 40;       // us
  int sniper_limit = 500;        // messages per second
  int deferral = 0;              // us
  const char* profile = "calm";  // which packets get lost
};

struct Preset {
  const char* name = "";
  const char* what_to_look_for = "";
  SimSetup setup;
};
[[nodiscard]] const std::array<Preset, 5>& Presets();

inline constexpr const char* kSetupScenario = "scenarios/default.ini";
// Like "world.seed=1", for ReadScenario() and for `sl_sim --set`.
[[nodiscard]] std::vector<std::string> SettingsOf(const SimSetup& setup);

}  // namespace strikeline

#endif  // STRIKELINE_VIEW_SETUP_H_
