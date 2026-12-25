#ifndef STRIKELINE_PROTOCOL_STREAM_DECODER_H_
#define STRIKELINE_PROTOCOL_STREAM_DECODER_H_

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>

#include "protocol/order_messages.h"
#include "protocol/wire.h"

namespace strikeline {

// Cuts the byte stream of one connection into messages, however the network
// has split it.
class StreamDecoder {
 public:
  explicit StreamDecoder(Sender sender) : sender_(sender) {}

  // Calls on_message(bytes) for each message that is now complete. The bytes
  // are valid during the call. on_message returns false to stop.
  //
  // Returns false if it was stopped, or if the length or the type of a message
  // is impossible. Nothing after that point can be decoded, so the connection
  // must be closed. Until Reset(), it decodes nothing more.
  template <class OnMessage>
  [[nodiscard]] bool Feed(std::span<const std::byte> bytes,
                          OnMessage&& on_message) {
    if (is_broken_) return false;
    is_broken_ = !Decode(bytes, on_message);
    return !is_broken_;
  }

  void Reset() {
    size_ = 0;
    is_broken_ = false;
  }

  [[nodiscard]] bool is_broken() const { return is_broken_; }

 private:
  template <class OnMessage>
  [[nodiscard]] bool Decode(std::span<const std::byte> bytes,
                            OnMessage& on_message) {
    while (!bytes.empty()) {
      if (!Collect(bytes, sizeof(MessageHeader))) return true;
      const auto header = Load<MessageHeader>(buffer_);
      if (header.length < sizeof(MessageHeader) ||
          header.length > buffer_.size() || !IsTypeOf(sender_, header.type)) {
        return false;
      }
      if (!Collect(bytes, header.length)) return true;
      size_ = 0;
      if (!on_message(std::span<const std::byte>(buffer_).first(header.length)))
        return false;
    }
    return true;
  }

  // Moves bytes to the buffer until it holds `target`. False if they ran out.
  bool Collect(std::span<const std::byte>& bytes, std::size_t target) {
    if (size_ < target) {
      const std::size_t count = std::min(target - size_, bytes.size());
      if (count > 0) std::memcpy(buffer_.data() + size_, bytes.data(), count);
      size_ += count;
      bytes = bytes.subspan(count);
    }
    return size_ >= target;
  }

  Sender sender_;
  bool is_broken_ = false;
  std::size_t size_ = 0;
  std::array<std::byte, kMaxMessageBytes> buffer_{};
};

}  // namespace strikeline

#endif  // STRIKELINE_PROTOCOL_STREAM_DECODER_H_
