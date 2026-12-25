#ifndef STRIKELINE_EXCHANGE_OUTPUT_QUEUE_H_
#define STRIKELINE_EXCHANGE_OUTPUT_QUEUE_H_

#include <array>
#include <cstddef>
#include <span>
#include <vector>

#include "protocol/order_messages.h"

namespace strikeline {

// The bytes that wait until one client takes them: first the answer to its
// logon with the fills that it missed, then new messages.
//
// All fills of a run would not fit into the buffer. They are copied from the
// fill log in small groups, each when the one before it has left.
class OutputQueue {
 public:
  // `capacity` limits the bytes of new messages.
  explicit OutputQueue(std::size_t capacity);

  // For a new connection. `missed` must stay valid until the connection ends.
  void Start(const LogonAck& ack, std::span<const Fill> missed);
  // Forgets everything.
  void Clear();

  // Returns false if the bytes do not fit; nothing is added then.
  [[nodiscard]] bool Add(std::span<const std::byte> bytes);

  // The next bytes to send. Empty only if none are waiting.
  [[nodiscard]] std::span<const std::byte> Next() const;
  // The client has taken the first `count` bytes of Next().
  void Remove(std::size_t count);

 private:
  static constexpr std::size_t kFillsPerGroup = 64;

  void LoadGroup();

  std::span<const Fill> missed_;  // not yet copied to group_
  std::array<std::byte, kFillsPerGroup * sizeof(Fill)> group_{};
  std::size_t group_begin_ = 0;
  std::size_t group_end_ = 0;

  // New messages, in a ring.
  std::vector<std::byte> ring_;
  std::size_t first_ = 0;
  std::size_t size_ = 0;
};

}  // namespace strikeline

#endif  // STRIKELINE_EXCHANGE_OUTPUT_QUEUE_H_
