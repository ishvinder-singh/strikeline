#ifndef STRIKELINE_BOOK_ORDER_INDEX_H_
#define STRIKELINE_BOOK_ORDER_INDEX_H_

#include <bit>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>

#include "base/check.h"
#include "base/types.h"

namespace strikeline {

// Maps order IDs to positions in the order pool.
//
// An open-addressing hash table with linear probing: an entry sits at its home
// position or in the next free one after it. Entries that follow a deleted one
// move back, so there are no markers for deleted entries that would make
// later searches longer.
class OrderIndex {
 public:
  static constexpr std::uint32_t kNone =
      std::numeric_limits<std::uint32_t>::max();

  // `max_entries` entries fill at most half of the table.
  explicit OrderIndex(std::size_t max_entries)
      : entries_(std::bit_ceil(2 * max_entries)),
        shift_(64 - std::countr_zero(entries_.size())) {
    SL_CHECK(max_entries >= 1);
  }

  [[nodiscard]] std::uint32_t Find(OrderId id) const {
    return entries_[PositionOf(id)].slot;
  }

  // `id` must not be in the table yet, and `slot` must not be kNone.
  void Insert(OrderId id, std::uint32_t slot) {
    Entry& entry = entries_[PositionOf(id)];
    SL_DCHECK(entry.slot == kNone);
    entry = {.id = id, .slot = slot};
  }

  // `id` must be in the table.
  void Erase(OrderId id) {
    std::size_t hole = PositionOf(id);
    SL_DCHECK(entries_[hole].slot != kNone);
    for (std::size_t i = Next(hole); entries_[i].slot != kNone; i = Next(i)) {
      // The entry may move to the hole if the hole is not before its home.
      if (Distance(Home(entries_[i].id), i) >= Distance(hole, i)) {
        entries_[hole] = entries_[i];
        hole = i;
      }
    }
    entries_[hole] = {};
  }

  void Clear() { entries_.assign(entries_.size(), {}); }

  // Where the search for `id` begins. Consecutive IDs land far apart, because
  // the multiplier is 2^64 divided by the golden ratio.
  [[nodiscard]] std::size_t Home(OrderId id) const {
    return static_cast<std::size_t>((id * 0x9e3779b97f4a7c15) >> shift_);
  }

 private:
  struct Entry {
    OrderId id = 0;
    std::uint32_t slot = kNone;  // kNone: the entry is free
  };

  // The position of `id`, or the free one where it belongs.
  [[nodiscard]] std::size_t PositionOf(OrderId id) const {
    std::size_t i = Home(id);
    while (entries_[i].slot != kNone && entries_[i].id != id) i = Next(i);
    return i;
  }

  [[nodiscard]] std::size_t Next(std::size_t i) const {
    return (i + 1) & (entries_.size() - 1);
  }

  // Steps from `from` to `to`, going around the end of the table.
  [[nodiscard]] std::size_t Distance(std::size_t from, std::size_t to) const {
    return (to - from) & (entries_.size() - 1);
  }

  std::vector<Entry> entries_;  // a power of two
  int shift_;
};

}  // namespace strikeline

#endif  // STRIKELINE_BOOK_ORDER_INDEX_H_
