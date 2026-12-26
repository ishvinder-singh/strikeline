#ifndef STRIKELINE_BASE_FIXED_QUEUE_H_
#define STRIKELINE_BASE_FIXED_QUEUE_H_

#include <cstddef>
#include <vector>

#include "base/check.h"

namespace strikeline {

// A first-in, first-out queue in memory that is reserved at construction.
template <class T>
class FixedQueue {
 public:
  explicit FixedQueue(std::size_t capacity) : items_(capacity) {}

  void push_back(const T& item) {
    SL_CHECK(!full());
    items_[Wrap(first_ + size_)] = item;
    ++size_;
  }

  void pop_front() {
    SL_CHECK(!empty());
    first_ = Wrap(first_ + 1);
    --size_;
  }

  [[nodiscard]] const T& front() const {
    SL_CHECK(!empty());
    return items_[first_];
  }

  [[nodiscard]] T& back() {
    SL_CHECK(!empty());
    return items_[Wrap(first_ + size_ - 1)];
  }

  // The item that entered as number `position` of those in the queue, from 0.
  [[nodiscard]] const T& operator[](std::size_t position) const {
    SL_CHECK(position < size_);
    return items_[Wrap(first_ + position)];
  }

  void clear() { size_ = 0; }

  [[nodiscard]] bool empty() const { return size_ == 0; }
  [[nodiscard]] bool full() const { return size_ == items_.size(); }
  [[nodiscard]] std::size_t size() const { return size_; }
  [[nodiscard]] std::size_t capacity() const { return items_.size(); }

 private:
  // For any position below twice the capacity.
  [[nodiscard]] std::size_t Wrap(std::size_t position) const {
    return position < items_.size() ? position : position - items_.size();
  }

  std::vector<T> items_;
  std::size_t first_ = 0;
  std::size_t size_ = 0;
};

}  // namespace strikeline

#endif  // STRIKELINE_BASE_FIXED_QUEUE_H_
