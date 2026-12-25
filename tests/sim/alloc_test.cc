#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <new>

#include "base/time.h"
#include "sim/core_scope.h"
#include "sim/faults.h"
#include "sim/maker_client.h"
#include "sim/sim_config.h"
#include "sim/simulator.h"

namespace {

constinit std::uint64_t core_allocations = 0;

// These replace what smart pointers and containers use.
// NOLINTBEGIN(cppcoreguidelines-no-malloc,cppcoreguidelines-owning-memory)

void* Allocate(std::size_t size) noexcept {
  if (strikeline::core_is_running) ++core_allocations;
  return std::malloc(size == 0 ? 1 : size);
}

}  // namespace

// The other forms call these, except for types with a large alignment, which
// nothing here has. AddressSanitizer has its own form with std::nothrow_t.
void* operator new(std::size_t size) {
  if (void* const memory = Allocate(size)) return memory;
  throw std::bad_alloc();
}
void* operator new(std::size_t size, const std::nothrow_t& /*tag*/) noexcept {
  return Allocate(size);
}
void operator delete(void* memory) noexcept { std::free(memory); }
void operator delete(void* memory, std::size_t /*size*/) noexcept {
  std::free(memory);
}
// NOLINTEND(cppcoreguidelines-no-malloc,cppcoreguidelines-owning-memory)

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
