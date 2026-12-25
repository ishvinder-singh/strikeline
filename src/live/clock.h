#ifndef STRIKELINE_LIVE_CLOCK_H_
#define STRIKELINE_LIVE_CLOCK_H_

#if defined(__x86_64__)
#include <x86intrin.h>

#include <cstdint>
#endif

#include "base/time.h"

namespace strikeline {

// The time since this object was made. It runs at the speed of the system's
// monotonic clock and never goes backwards on one thread.
//
// On x86-64, it reads the processor's time stamp counter, which takes less time
// than to ask the system. That needs a counter that runs at the same speed in
// every state of the processor.
class Clock {
 public:
  // Takes 50 ms if it has to measure the speed of the counter.
  Clock();

  [[nodiscard]] TimeNs Now() const {
#if defined(__x86_64__)
    if (ns_per_tick_ > 0) {
      return static_cast<TimeNs>(static_cast<double>(__rdtsc() - first_tick_) *
                                 ns_per_tick_);
    }
#endif
    return SystemNow() - start_;
  }

  [[nodiscard]] bool uses_counter() const { return ns_per_tick_ > 0; }

 private:
  static TimeNs SystemNow();

  TimeNs start_;
  double ns_per_tick_ = 0;  // 0: ask the system
#if defined(__x86_64__)
  std::uint64_t first_tick_ = 0;
#endif
};

}  // namespace strikeline

#endif  // STRIKELINE_LIVE_CLOCK_H_
