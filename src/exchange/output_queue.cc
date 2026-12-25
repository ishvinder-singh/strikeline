#include "exchange/output_queue.h"

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <span>

#include "base/check.h"
#include "protocol/order_messages.h"

namespace strikeline {

OutputQueue::OutputQueue(std::size_t capacity) : ring_(capacity) {}

void OutputQueue::Start(const LogonAck& ack, std::span<const Fill> missed) {
  Clear();
  std::memcpy(group_.data(), &ack, sizeof(ack));
  group_end_ = sizeof(ack);
  missed_ = missed;
}

void OutputQueue::Clear() {
  missed_ = {};
  group_begin_ = group_end_ = 0;
  first_ = size_ = 0;
}

bool OutputQueue::Add(std::span<const std::byte> bytes) {
  if (bytes.size() > ring_.size() - size_) return false;
  const std::size_t end = (first_ + size_) % ring_.size();
  const std::size_t before_wrap = std::min(bytes.size(), ring_.size() - end);
  std::memcpy(ring_.data() + end, bytes.data(), before_wrap);
  std::memcpy(ring_.data(), bytes.data() + before_wrap,
              bytes.size() - before_wrap);
  size_ += bytes.size();
  return true;
}

std::span<const std::byte> OutputQueue::Next() const {
  if (group_begin_ < group_end_) {
    return std::span(group_).subspan(group_begin_, group_end_ - group_begin_);
  }
  return {ring_.data() + first_, std::min(size_, ring_.size() - first_)};
}

void OutputQueue::Remove(std::size_t count) {
  SL_CHECK(count <= Next().size());
  if (group_begin_ < group_end_) {
    group_begin_ += count;
    if (group_begin_ == group_end_) LoadGroup();
  } else {
    first_ = (first_ + count) % ring_.size();
    size_ -= count;
  }
}

void OutputQueue::LoadGroup() {
  const std::size_t count = std::min(missed_.size(), kFillsPerGroup);
  group_begin_ = 0;
  group_end_ = count * sizeof(Fill);
  for (std::size_t i = 0; i < count; ++i) {
    Fill fill = missed_[i];
    fill.header.flags = kResent;
    std::memcpy(group_.data() + i * sizeof(Fill), &fill, sizeof(Fill));
  }
  missed_ = missed_.subspan(count);
}

}  // namespace strikeline
