#ifndef STRIKELINE_SIM_SIM_CONFIG_H_
#define STRIKELINE_SIM_SIM_CONFIG_H_

#include <cstdint>
#include <string>

#include "base/config.h"
#include "base/time.h"
#include "maker/maker_config.h"
#include "world/world_config.h"

namespace strikeline {

// A configuration file for a simulation: the world, the market maker and the
// section [sim].
struct SimConfig {
  WorldConfig world;
  MakerConfig maker;

  // The least time from sending to arrival. Each message takes longer by a
  // random time with the mean `delay_jitter`.
  TimeNs delay_line_a = 10 * kMicrosecond;  // snapshots too
  TimeNs delay_line_b = 12 * kMicrosecond;
  TimeNs delay_tcp = 10 * kMicrosecond;
  TimeNs delay_jitter = kMicrosecond;

  // How long the market maker needs. A message leaves `cost_message` after the
  // one before it, and the first one `cost_event` later, after an event that
  // changed all option prices `cost_reprice` later still.
  TimeNs cost_event = kMicrosecond;
  TimeNs cost_reprice = 5 * kMicrosecond;
  TimeNs cost_message = kMicrosecond;
  // From the beginning of a fit to its effect on the quotes.
  TimeNs fit_cost = 200 * kMicrosecond;

  std::string profile = "calm";
  std::string faults_file;  // replaces the profile
  std::string journal;      // where to write it
};

// `sim` must outlive `config`.
void AddSimKeys(Config& config, SimConfig& sim);

// What the ranges of the single keys do not cover. Returns the first error, or
// an empty string.
[[nodiscard]] std::string CheckSimConfig(const SimConfig& sim);

// Draws the settings that decide how the market maker and the exchange work
// with each other, for tests that should reach many situations. The rate of
// moves becomes 0.1 to 2 times what it was, and the message limit at most 8
// times. Half of the market makers that would fit the volatility know it.
void DrawSettings(std::uint64_t seed, SimConfig& sim);

// The random part of hardly any delay is longer.
[[nodiscard]] TimeNs LargestJitter(const SimConfig& sim);

[[nodiscard]] ExchangeRules MakeExchangeRules(const WorldConfig& world);

}  // namespace strikeline

#endif  // STRIKELINE_SIM_SIM_CONFIG_H_
