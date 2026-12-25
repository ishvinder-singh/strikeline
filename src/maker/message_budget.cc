#include "maker/message_budget.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>

#include "base/check.h"
#include "base/time.h"

namespace strikeline {

// At the start, the ring holds sends that no longer count at time 0.
MessageBudget::MessageBudget(const Config& config)
    : window_(config.window + config.jitter_allowance),
      backoff_(config.backoff),
      sends_(config.limit, -window_) {
  SL_CHECK(config.limit > 0);
}

void MessageBudget::OnSend(TimeNs now) {
  sends_[oldest_] = now;
  oldest_ = oldest_ + 1 < sends_.size() ? oldest_ + 1 : 0;
}

void MessageBudget::OnLogon(TimeNs now, std::uint32_t used) {
  std::ranges::fill(sends_, now - window_);
  for (std::uint32_t i = 0; i < std::min(used, limit()); ++i) OnSend(now);
}

std::uint32_t MessageBudget::Available(TimeNs now) const {
  if (backs_off(now)) return 0;
  // Sends ascend, so those that no longer count come first.
  std::uint32_t low = 0;
  std::uint32_t high = limit();
  while (low < high) {
    const std::uint32_t middle = (low + high) / 2;
    if (now - Send(middle) >= window_) {
      low = middle + 1;
    } else {
      high = middle;
    }
  }
  return low;
}

TimeNs MessageBudget::WhenAvailable(TimeNs now, std::uint32_t count) const {
  if (count > limit()) return kNever;
  TimeNs time = std::max(now, backoff_end_);
  if (count > 0) time = std::max(time, Send(count - 1) + window_);
  return time;
}

}  // namespace strikeline
