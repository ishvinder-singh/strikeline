#ifndef STRIKELINE_MAKER_MESSAGE_BUDGET_H_
#define STRIKELINE_MAKER_MESSAGE_BUDGET_H_

#include <cstddef>
#include <cstdint>
#include <vector>

#include "base/time.h"

namespace strikeline {

// Counts the market maker's own requests, to stay within the exchange's limit.
//
// The exchange counts a request when it arrives, and the time on the way
// varies. So the window here is longer than the exchange's by the largest
// variation, and then the exchange never sees more than the limit in its own.
class MessageBudget {
 public:
  struct Config {
    std::uint32_t limit = 0;  // above 0
    TimeNs window = 0;        // of the exchange
    TimeNs jitter_allowance = 0;
    TimeNs backoff = 0;
  };
  explicit MessageBudget(const Config& config);

  // Every request counts, also one that the exchange rejects. More than the
  // limit may be sent: the oldest is then forgotten.
  void OnSend(TimeNs now);
  // The exchange has rejected a request for its limit all the same. For a while
  // nothing is available.
  void OnThrottled(TimeNs now) { backoff_end_ = now + backoff_; }
  // At the logon the exchange says how many requests count at the moment.
  void OnLogon(TimeNs now, std::uint32_t used);

  [[nodiscard]] std::uint32_t Available(TimeNs now) const;
  // When `count` messages are available, if none is sent until then. `now` if
  // they are, kNever if `count` is above the limit.
  [[nodiscard]] TimeNs WhenAvailable(TimeNs now, std::uint32_t count) const;
  [[nodiscard]] bool backs_off(TimeNs now) const { return now < backoff_end_; }
  [[nodiscard]] std::uint32_t limit() const {
    return static_cast<std::uint32_t>(sends_.size());
  }

 private:
  // The oldest of the last `limit` sends is number 0.
  [[nodiscard]] TimeNs Send(std::size_t number) const {
    const std::size_t slot = oldest_ + number;
    return sends_[slot < sends_.size() ? slot : slot - sends_.size()];
  }

  TimeNs window_;
  TimeNs backoff_;
  TimeNs backoff_end_ = 0;
  std::vector<TimeNs> sends_;  // a ring that is always full
  std::size_t oldest_ = 0;
};

}  // namespace strikeline

#endif  // STRIKELINE_MAKER_MESSAGE_BUDGET_H_
