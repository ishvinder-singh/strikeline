#ifndef STRIKELINE_TESTS_SEEDS_H_
#define STRIKELINE_TESTS_SEEDS_H_

#include <cstdint>
#include <cstdlib>
#include <string>

#include "gtest/gtest.h"

namespace strikeline {

// The value of SL_SEED in the environment, or 0.
inline std::uint64_t FixedSeed() {
  // NOLINTNEXTLINE(concurrency-mt-unsafe): nothing changes the environment.
  const char* const text = std::getenv("SL_SEED");
  return text == nullptr ? 0 : std::strtoull(text, nullptr, 10);
}

// Calls check(seed) for seeds 1 to `count` and stops at the first failure,
// which names its seed. SL_SEED=<n> in the environment runs that seed alone.
// Returns whether all seeds ran, so that a test may expect every case to have
// occurred.
template <typename Check>
bool ForEachSeed(std::uint64_t count, Check check) {
  const std::uint64_t fixed = FixedSeed();
  const std::uint64_t first = fixed == 0 ? 1 : fixed;
  if (fixed != 0) count = fixed;
  for (std::uint64_t seed = first;
       seed <= count && !testing::Test::HasFailure(); ++seed) {
    SCOPED_TRACE("repeat with SL_SEED=" + std::to_string(seed));
    check(seed);
  }
  return fixed == 0 && !testing::Test::HasFailure();
}

}  // namespace strikeline

#endif  // STRIKELINE_TESTS_SEEDS_H_
