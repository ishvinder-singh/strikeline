#ifndef STRIKELINE_TESTS_SEEDS_H_
#define STRIKELINE_TESTS_SEEDS_H_

#include <cstdint>
#include <cstdlib>
#include <string>

#include "gtest/gtest.h"

namespace strikeline {

// Calls check(seed) for seeds 1 to `count` and stops at the first failure,
// which names its seed. SL_SEED=<n> in the environment runs that seed alone.
template <typename Check>
void ForEachSeed(std::uint64_t count, Check check) {
  std::uint64_t first = 1;
  // NOLINTNEXTLINE(concurrency-mt-unsafe): nothing changes the environment.
  if (const char* fixed = std::getenv("SL_SEED"); fixed != nullptr) {
    first = std::strtoull(fixed, nullptr, 10);
    count = first;
  }
  for (std::uint64_t seed = first;
       seed <= count && !testing::Test::HasFailure(); ++seed) {
    SCOPED_TRACE("repeat with SL_SEED=" + std::to_string(seed));
    check(seed);
  }
}

}  // namespace strikeline

#endif  // STRIKELINE_TESTS_SEEDS_H_
