#include "view/setup.h"

#include <array>
#include <string>
#include <vector>

namespace strikeline {

const std::array<Preset, 5>& Presets() {
  static constexpr std::array<Preset, 5> kPresets = {{
      {.name = "The default market",
       .what_to_look_for =
           "Jump to the next move and play at 0.0001x: the quotes that would "
           "lose money turn orange until they are replaced or deleted.",
       .setup = {}},
      {.name = "Too few messages",
       .what_to_look_for =
           "With 15 messages per second, the budget runs out, and the fast "
           "trader takes more from the old quotes than the market maker earns.",
       .setup = {.policy = "worst_first", .message_limit = 15}},
      {.name = "One message in reserve",
       .what_to_look_for =
           "The same market, but the last message is kept to delete all "
           "quotes: the loss nearly disappears, and the quotes are live for "
           "less time.",
       .setup = {.message_limit = 15}},
      {.name = "A faster opponent",
       .what_to_look_for =
           "A trader who reacts in 20 us takes more than the market maker "
           "earns, until you set the deferral to 100 us and run again.",
       .setup = {.sniper_latency = 20}},
      {.name = "Lost packets",
       .what_to_look_for =
           "Jump to the next gap: both lines have lost a packet, and after "
           "200 us the market maker deletes its quotes and waits for a "
           "snapshot.",
       .setup = {.profile = "lossy"}},
  }};
  return kPresets;
}

std::vector<std::string> SettingsOf(const SimSetup& setup) {
  return {
      "world.duration=10s",
      "world.seed=" + std::to_string(setup.seed),
      std::string("maker.policy=") + setup.policy,
      "exchange.throttle_limit=" + std::to_string(setup.message_limit),
      "world.sniper_latency=" + std::to_string(setup.sniper_latency) + "us",
      "world.sniper_limit=" + std::to_string(setup.sniper_limit),
      "exchange.deferral=" + std::to_string(setup.deferral) + "us",
      std::string("sim.profile=") + setup.profile,
  };
}

}  // namespace strikeline
