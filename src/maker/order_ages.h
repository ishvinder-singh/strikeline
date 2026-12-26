#ifndef STRIKELINE_MAKER_ORDER_AGES_H_
#define STRIKELINE_MAKER_ORDER_AGES_H_

#include <cstddef>
#include <utility>

#include "base/fixed_queue.h"
#include "base/time.h"
#include "base/types.h"

namespace strikeline {

// Tells which orders of a book have settled, which means that they have been
// known for some time. The exchange's order IDs ascend, so these are the orders
// up to the highest ID that was known back then.
class OrderAges {
 public:
  explicit OrderAges(TimeNs settle_time)
      : settle_time_(settle_time), step_(settle_time / kSteps + 1) {}

  // `highest` is the highest ID that is known now.
  void Update(TimeNs now, OrderId highest) {
    Settle(now);
    if (highest <= highest_) return;
    highest_ = highest;
    // IDs that become known within one step share an entry, which limits the
    // number of entries. They settle up to one step later than they could.
    if (recent_.empty() || now > recent_.back().known) {
      recent_.push_back({.known = now + step_, .highest = highest});
    } else {
      recent_.back().highest = highest;
    }
  }

  // As if all orders had become known only now.
  void Restart(TimeNs now) {
    settled_ = 0;
    recent_.clear();
    Update(now, std::exchange(highest_, 0));
  }

  // All orders up to this ID have settled.
  [[nodiscard]] OrderId SettledAt(TimeNs now) {
    Settle(now);
    return settled_;
  }

  // When an order settles that is known but has not settled yet.
  [[nodiscard]] TimeNs WhenSettled(OrderId id) const {
    for (std::size_t i = 0; i < recent_.size(); ++i) {
      if (recent_[i].highest >= id) return recent_[i].known + settle_time_;
    }
    return kNever;
  }

 private:
  static constexpr int kSteps = 64;
  struct Entry {
    TimeNs known = 0;  // at the latest
    OrderId highest = 0;
  };

  void Settle(TimeNs now) {
    while (!recent_.empty() && recent_.front().known + settle_time_ <= now) {
      settled_ = recent_.front().highest;
      recent_.pop_front();
    }
  }

  TimeNs settle_time_;
  TimeNs step_;
  OrderId settled_ = 0;
  OrderId highest_ = 0;
  // The entries that have not settled are more than one step apart.
  FixedQueue<Entry> recent_{kSteps + 2};
};

}  // namespace strikeline

#endif  // STRIKELINE_MAKER_ORDER_AGES_H_
