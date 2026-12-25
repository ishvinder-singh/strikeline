#ifndef STRIKELINE_EXCHANGE_SLIDING_WINDOW_H_
#define STRIKELINE_EXCHANGE_SLIDING_WINDOW_H_

#include <cstddef>
#include <cstdint>

#include "base/fixed_queue.h"
#include "base/time.h"

namespace strikeline {

// Accepts at most `limit` requests in any time span of `length`. A counter that
// starts again at fixed times would let through twice as many around each
// restart. A limit of 0 accepts everything.
class SlidingWindow {
 public:
  SlidingWindow(std::uint32_t limit, TimeNs length)
      : length_(length), accepted_(limit) {}

  [[nodiscard]] bool Accept(TimeNs now) {
    if (limit() == 0) return true;
    Forget(now);
    if (accepted_.full()) return false;
    accepted_.push_back(now);
    return true;
  }

  // Accepted requests that still count.
  [[nodiscard]] std::uint32_t Used(TimeNs now) {
    Forget(now);
    return static_cast<std::uint32_t>(accepted_.size());
  }

  void Clear() { accepted_.clear(); }

  [[nodiscard]] std::uint32_t limit() const {
    return static_cast<std::uint32_t>(accepted_.capacity());
  }

 private:
  // A request accepted at time t counts until just before t + length.
  void Forget(TimeNs now) {
    while (!accepted_.empty() && now - accepted_.front() >= length_)
      accepted_.pop_front();
  }

  TimeNs length_;
  FixedQueue<TimeNs> accepted_;
};

}  // namespace strikeline

#endif  // STRIKELINE_EXCHANGE_SLIDING_WINDOW_H_
