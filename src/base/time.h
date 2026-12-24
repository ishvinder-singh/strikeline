#ifndef STRIKELINE_BASE_TIME_H_
#define STRIKELINE_BASE_TIME_H_

#include <cstdint>
#include <limits>

namespace strikeline {

// Nanoseconds, for points in time and for durations.
using TimeNs = std::int64_t;

inline constexpr TimeNs kMicrosecond = 1'000;
inline constexpr TimeNs kMillisecond = 1'000'000;
inline constexpr TimeNs kSecond = 1'000'000'000;
inline constexpr TimeNs kNever = std::numeric_limits<TimeNs>::max();

}  // namespace strikeline

#endif  // STRIKELINE_BASE_TIME_H_
