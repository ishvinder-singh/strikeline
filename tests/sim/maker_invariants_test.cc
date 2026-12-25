#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <string>

#include "apps/scenario.h"
#include "base/time.h"
#include "journal/journal.h"
#include "journal/records.h"
#include "sim/faults.h"
#include "sim/invariants.h"
#include "sim/maker_client.h"
#include "sim/sim_config.h"
#include "sim/simulator.h"

namespace strikeline {
namespace {

// The exchange deletes all quotes about once per second. To come back takes
// five messages, and ten per second are allowed.
TEST(MakerInvariants, RecoveryAllowsForProtection) {
  SimInput input;
  input.config.maker.vol_source = "true";
  input.config.maker.policy = "batch";
  input.config.maker.protection_window = 838 * kMillisecond;
  input.config.maker.protection_volume = 60;
  input.config.world.max_quote_entries = 59;
  input.config.world.throttle_limit = 10;
  input.config.world.move_rate = 40;
  input.config.world.duration = 10 * kSecond;
  input.config.world.seed = 15;
  // At the start, all messages are still available. A lost snapshot does no
  // damage, but the check begins again.
  input.faults.push_back(
      {.start = 2 * kSecond, .type = FaultType::kLostSnapshots, .count = 1});
  MakerClient client(input.config);
  Simulator simulator(input, client);
  simulator.Run();
  EXPECT_EQ(simulator.violation().value_or(Violation{}).what, "");

  const auto journal = JournalReader::Open(simulator.journal());
  int acted = 0;
  for (std::size_t i = 0; journal && i < journal->size(); ++i) {
    if ((*journal)[i].type == RecordType::kProtectionActed) ++acted;
  }
  EXPECT_GE(acted, 10);
}

// Runs without faults, with the settings that a seed draws.
std::string ViolationOf(std::uint64_t seed) {
  SimInput input = ReadScenario(SL_SOURCE_DIR "/scenarios/base.ini", {});
  input.config.world.duration = 20 * kSecond;
  input.config.world.seed = static_cast<std::int64_t>(seed);
  DrawSettings(seed, input.config);
  MakerClient client(input.config);
  Simulator simulator(input, client);
  simulator.Run();
  return simulator.violation().value_or(Violation{}).what;
}

// The market maker leaves with a delta of 1,346. The best price of the future
// has 100 contracts, so the hedge takes 13 orders, of seven messages per
// second.
TEST(MakerInvariants, RecoveryAllowsForHedges) {
  EXPECT_EQ(ViolationOf(1927), "");
}

// The future moves 19 times per second. 14 messages replace all quotes, and 32
// per second are allowed. So the market maker is never done.
TEST(MakerInvariants, RecoveryAllowsForABusyMarket) {
  EXPECT_EQ(ViolationOf(929), "");
}

}  // namespace
}  // namespace strikeline
