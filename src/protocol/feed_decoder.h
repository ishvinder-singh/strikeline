#ifndef STRIKELINE_PROTOCOL_FEED_DECODER_H_
#define STRIKELINE_PROTOCOL_FEED_DECODER_H_

#include <cstddef>
#include <cstdint>
#include <span>

#include "protocol/feed_messages.h"
#include "protocol/wire.h"

namespace strikeline {

enum class PacketError : std::uint8_t {
  kNone,
  kShorterThanHeader,
  kWrongLength,
  kBadHeader,   // unknown channel or kind
  kBadMessage,  // unknown type, wrong size or side, or not allowed in this kind
  kDoesNotFill,  // the messages end before or after the packet
};
inline constexpr std::size_t kPacketErrorCount = 6;

// Accepts any bytes. Says nothing about instruments, prices and quantities.
[[nodiscard]] PacketError CheckPacket(std::span<const std::byte> packet);

// Calls handler(message) for each message, in its own type and in order. Only
// for packets without an error.
template <class Handler>
void ForEachMessage(std::span<const std::byte> packet, Handler&& handler) {
  auto rest = packet.subspan(sizeof(PacketHeader));
  while (!rest.empty()) {
    const auto start = Load<FeedMessageStart>(rest);
    switch (start.type) {
      case FeedMessageType::kOrderAdd:
        handler(Load<OrderAdd>(rest));
        break;
      case FeedMessageType::kOrderDelete:
        handler(Load<OrderDelete>(rest));
        break;
      case FeedMessageType::kOrderReduce:
        handler(Load<OrderReduce>(rest));
        break;
      case FeedMessageType::kOrderExecute:
        handler(Load<OrderExecute>(rest));
        break;
      case FeedMessageType::kSnapshotBegin:
        handler(Load<SnapshotBegin>(rest));
        break;
      case FeedMessageType::kSnapshotEnd:
        handler(Load<SnapshotEnd>(rest));
        break;
    }
    rest = rest.subspan(start.size);
  }
}

}  // namespace strikeline

#endif  // STRIKELINE_PROTOCOL_FEED_DECODER_H_
