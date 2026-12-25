#include "sim/maker_invariants.h"

#include <gtest/gtest.h>

#include <cstddef>

#include "base/time.h"
#include "journal/journal.h"
#include "journal/records.h"
#include "sim/faults.h"
#include "sim/invariants.h"
#include "sim/maker_client.h"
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

}  // namespace
}  // namespace strikeline
