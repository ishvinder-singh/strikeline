#ifndef STRIKELINE_BASE_RING_H_
#define STRIKELINE_BASE_RING_H_

#include <algorithm>
#include <atomic>
#include <bit>
#include <cstddef>
#include <span>
#include <type_traits>
#include <vector>

#include "base/check.h"

namespace strikeline {

// A first-in, first-out queue between two threads, in memory that is reserved
// at construction. One thread only calls TryPush, the other one only Front and
// Pop. No call ever waits for the other thread.
template <class T>
// The gaps between the members are wanted.
// NOLINTNEXTLINE(clang-analyzer-optin.performance.Padding)
class Ring {
  static_assert(std::is_trivially_copyable_v<T>);

 public:
  // The capacity must be a power of two.
  explicit Ring(std::size_t capacity) : slots_(capacity), mask_(capacity - 1) {
    SL_CHECK(std::has_single_bit(capacity));
  }

  // Adds all items in one step, or none if there is too little room.
  [[nodiscard]] bool TryPush(std::span<const T> items) {
    const std::size_t end = written_.load(std::memory_order_relaxed);
    if (items.size() > slots_.size() - (end - seen_read_)) {
      // Pairs with the release in Pop: the reader is done with these slots.
      seen_read_ = read_.load(std::memory_order_acquire);
      if (items.size() > slots_.size() - (end - seen_read_)) return false;
    }
    const std::size_t start = end & mask_;
    const std::size_t first = std::min(items.size(), slots_.size() - start);
    std::ranges::copy(items.first(first), slots_.begin() + Offset(start));
    std::ranges::copy(items.subspan(first), slots_.begin());
    // Pairs with the acquire in Front: the items are written.
    written_.store(end + items.size(), std::memory_order_release);
    return true;
  }
  [[nodiscard]] bool TryPush(const T& item) {
    return TryPush(std::span(&item, 1));
  }

  // The oldest items, as many as lie in one piece of memory. Empty only if the
  // ring is empty. They stay valid until Pop.
  [[nodiscard]] std::span<const T> Front() {
    const std::size_t begin = read_.load(std::memory_order_relaxed);
    if (seen_written_ == begin)
      seen_written_ = written_.load(std::memory_order_acquire);
    const std::size_t start = begin & mask_;
    return std::span<const T>(slots_).subspan(
        start, std::min(seen_written_ - begin, slots_.size() - start));
  }

  // Removes the first `count` items of Front().
  void Pop(std::size_t count) {
    const std::size_t begin = read_.load(std::memory_order_relaxed);
    SL_DCHECK(count <= seen_written_ - begin);
    read_.store(begin + count, std::memory_order_release);
  }

 private:
  // Two threads that write to the same line slow each other down. The lines of
  // Apple's processors have 128 bytes, and those of x86-64 are fetched in
  // pairs.
  static constexpr std::size_t kLine = 128;

  static constexpr std::ptrdiff_t Offset(std::size_t index) {
    return static_cast<std::ptrdiff_t>(index);
  }

  std::vector<T> slots_;
  std::size_t mask_;
  // How many items have ever been written and read. Each side also keeps the
  // last value that it has seen of the other's, and looks again only if that
  // one does not suffice.
  alignas(kLine) std::atomic<std::size_t> written_ = 0;
  std::size_t seen_read_ = 0;
  alignas(kLine) std::atomic<std::size_t> read_ = 0;
  std::size_t seen_written_ = 0;
};

}  // namespace strikeline

#endif  // STRIKELINE_BASE_RING_H_
