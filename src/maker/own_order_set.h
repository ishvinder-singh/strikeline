#ifndef STRIKELINE_MAKER_OWN_ORDER_SET_H_
#define STRIKELINE_MAKER_OWN_ORDER_SET_H_

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <vector>

#include "base/types.h"
#include "maker/path_messages.h"

namespace strikeline {

// The market maker's own orders, for as long as they are in the options' book.
class OwnOrderSet {
 public:
  static constexpr std::size_t kMaxRanges = 4'096;

  OwnOrderSet() { ranges_.reserve(kMaxRanges); }

  void Add(const OwnOrders& orders) {
    if (ranges_.size() == kMaxRanges) {
      // Better to take orders of others for own ones than the other way round.
      ranges_.back().last = orders.last;
    } else {
      ranges_.push_back({.first = orders.first, .last = orders.last});
    }
  }

  // Whether the order is an own one. Also notes that it is still there.
  [[nodiscard]] bool Find(OrderId id) {
    const auto after = std::ranges::upper_bound(ranges_, id, {}, &Range::first);
    if (after == ranges_.begin()) return false;
    Range& range = *std::prev(after);
    if (range.last < id) return false;
    range.is_there = true;
    return true;
  }

  // Forgets the orders up to `last` that Find has not met since the last call.
  // Later ones may not have reached the book yet.
  void RemoveGone(OrderId last) {
    std::erase_if(ranges_, [last](const Range& range) {
      return !range.is_there && range.last <= last;
    });
    for (Range& range : ranges_) range.is_there = false;
  }

 private:
  struct Range {
    OrderId first = 0;
    OrderId last = 0;
    bool is_there = false;
  };

  std::vector<Range> ranges_;  // ascending
};

}  // namespace strikeline

#endif  // STRIKELINE_MAKER_OWN_ORDER_SET_H_
