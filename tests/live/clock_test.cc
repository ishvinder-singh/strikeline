#include "live/clock.h"

#include <gtest/gtest.h>
#include <time.h>  // NOLINT(modernize-deprecated-headers): clock_gettime

#include <algorithm>
#include <cstdlib>

#include "base/check.h"
#include "base/time.h"

namespace strikeline {
namespace {

// Not std::chrono::steady_clock: on macOS that is another clock, and its speed
// differs while the system corrects its time.
TimeNs MonotonicNow() {
  timespec time{};
  // <ctime> has the constant only on POSIX systems, which the tool ignores.
  // NOLINTNEXTLINE(misc-include-cleaner)
  SL_CHECK(clock_gettime(CLOCK_MONOTONIC, &time) == 0);
  return TimeNs{time.tv_sec} * kSecond + time.tv_nsec;
}

// How far the clock is behind. A pause between the two readings makes the
// difference smaller, so the largest one of many is right.
TimeNs Offset(const Clock& clock) {
  TimeNs largest = 0;
  for (int i = 0; i < 100; ++i)
    largest = std::max(largest, MonotonicNow() - clock.Now());
  return largest;
}

TEST(Clock, AgreesWithMonotonic) {
  const Clock clock;
  const TimeNs offset = Offset(clock);
  const TimeNs start = MonotonicNow();
  // After 200 ms, 20 parts per million are 4 us.
  while (MonotonicNow() < start + 200 * kMillisecond) {
  }
  EXPECT_LT(std::abs(Offset(clock) - offset), 5 * kMicrosecond);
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
