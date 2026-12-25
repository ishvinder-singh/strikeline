#include "live/clock.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>

#include "base/time.h"

namespace strikeline {
namespace {

TimeNs SteadyNow() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

// Both clocks are read one after the other, and between the two readings the
// system may run something else. So of many comparisons, the best one counts.
TimeNs SmallestDifference(const Clock& clock, TimeNs offset) {
  TimeNs smallest = kNever;
  for (int i = 0; i < 100; ++i)
    smallest = std::min(smallest, std::abs(SteadyNow() - offset - clock.Now()));
  return smallest;
}

TEST(Clock, AgreesWithMonotonic) {
  const Clock clock;
  const TimeNs offset = SteadyNow() - clock.Now();
  const TimeNs start = SteadyNow();
  // After 200 ms, 20 parts per million are 4 us.
  while (SteadyNow() < start + 200 * kMillisecond) {
  }
  EXPECT_LT(SmallestDifference(clock, offset), 5 * kMicrosecond);
}

TEST(Clock, NeverGoesBackwards) {
  const Clock clock;
  TimeNs last = clock.Now();
  EXPECT_GE(last, 0);
  for (int i = 0; i < 1'000'000; ++i) {
    const TimeNs now = clock.Now();
    ASSERT_GE(now, last);
    last = now;
  }
}

}  // namespace
}  // namespace strikeline
