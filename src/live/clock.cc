#include "live/clock.h"

#include <time.h>  // NOLINT(modernize-deprecated-headers): clock_gettime

#if defined(__x86_64__)
#include <cpuid.h>
#include <x86intrin.h>

#include <algorithm>
#include <cstdint>
#include <limits>
#endif

#include "base/check.h"
#include "base/time.h"

namespace strikeline {

#if defined(__x86_64__)
namespace {

// What Linux shows as "constant_tsc" and "nonstop_tsc".
bool CounterIsSteady() {
  unsigned int a = 0;
  unsigned int b = 0;
  unsigned int c = 0;
  unsigned int d = 0;
  constexpr unsigned int kPowerManagement = 0x80000007;
  constexpr unsigned int kSteadyBit = 1U << 8;
  return __get_cpuid(kPowerManagement, &a, &b, &c, &d) != 0 &&
         (d & kSteadyBit) != 0;
}

struct Reading {
  std::uint64_t tick = 0;
  TimeNs time = 0;
};

// Both clocks at the same moment. Of several attempts, the one counts in which
// the least time has passed between the readings of the counter.
Reading ReadBoth(TimeNs (*system_now)()) {
  Reading best;
  std::uint64_t shortest = std::numeric_limits<std::uint64_t>::max();
  for (int i = 0; i < 20; ++i) {
    const std::uint64_t before = __rdtsc();
    const TimeNs time = system_now();
    const std::uint64_t passed = __rdtsc() - before;
    if (passed >= shortest) continue;
    shortest = passed;
    best = {.tick = before + passed / 2, .time = time};
  }
  return best;
}

}  // namespace
#endif

TimeNs Clock::SystemNow() {
  timespec time{};
  // <ctime> has the constant only on POSIX systems, which the tool ignores.
  // NOLINTNEXTLINE(misc-include-cleaner)
  SL_CHECK(clock_gettime(CLOCK_MONOTONIC, &time) == 0);
  return TimeNs{time.tv_sec} * kSecond + time.tv_nsec;
}

Clock::Clock() : start_(SystemNow()) {
#if defined(__x86_64__)
  if (!CounterIsSteady()) return;
  const Reading first = ReadBoth(&SystemNow);
  while (SystemNow() < first.time + 50 * kMillisecond) {
  }
  const Reading last = ReadBoth(&SystemNow);
  ns_per_tick_ = static_cast<double>(last.time - first.time) /
                 static_cast<double>(last.tick - first.tick);
  first_tick_ = first.tick;
  start_ = first.time;
#endif
}

}  // namespace strikeline
