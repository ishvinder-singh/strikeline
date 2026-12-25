#include <gtest/gtest.h>

#include "base/time.h"
#include "sim/faults.h"
#include "sim/maker_client.h"
#include "sim/sim_config.h"
#include "sim/simulator.h"
#include "tests/allocations.h"

namespace strikeline {
namespace {

TEST(Alloc, CoreDoesNotAllocateAfterStart) {
  for (const char* const policy : {"batch", "worst_first", "delete_requote",
                                   "reserve_delete", "cost_based"}) {
    for (const char* const profile : {"calm", "hostile"}) {
      SimInput input;
      input.config.world.surface_sd = 0;
      input.config.world.duration = 10 * kSecond;
      input.config.maker.vol_source = "true";
      input.config.maker.policy = policy;
      input.config.maker.protection_window = 100 * kMillisecond;
      input.faults = DrawFaults(profile, 1, input.config.world.duration);
      MakerClient client(input.config);
      Simulator simulator(input, client);
      core_allocations = 0;
      simulator.Run();
      EXPECT_EQ(core_allocations, 0u) << policy << ", " << profile;
      EXPECT_FALSE(simulator.violation());
    }
  }
}

}  // namespace
}  // namespace strikeline
