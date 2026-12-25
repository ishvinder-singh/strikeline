#include "protocol/feed_decoder.h"

#include <cstddef>
#include <span>

#include "base/types.h"
#include "protocol/feed_messages.h"
#include "protocol/wire.h"

namespace strikeline {
namespace {

// 0 if packets of this kind cannot contain the type.
std::size_t SizeOf(FeedMessageType type, PacketKind kind) {
  const bool snapshot = kind == PacketKind::kSnapshot;
  const bool incremental = kind == PacketKind::kIncremental;
  switch (type) {
    case FeedMessageType::kOrderAdd:
      return snapshot || incremental ? sizeof(OrderAdd) : 0;
    case FeedMessageType::kOrderDelete:
      return incremental ? sizeof(OrderDelete) : 0;
    case FeedMessageType::kOrderReduce:
      return incremental ? sizeof(OrderReduce) : 0;
    case FeedMessageType::kOrderExecute:
      return incremental ? sizeof(OrderExecute) : 0;
    case FeedMessageType::kSnapshotBegin:
      return snapshot ? sizeof(SnapshotBegin) : 0;
    case FeedMessageType::kSnapshotEnd:
      return snapshot ? sizeof(SnapshotEnd) : 0;
  }
  return 0;
}

bool HasSide(FeedMessageType type) {
  return type != FeedMessageType::kSnapshotBegin &&
         type != FeedMessageType::kSnapshotEnd;
}

}  // namespace

PacketError CheckPacket(std::span<const std::byte> packet) {
  if (packet.size() < sizeof(PacketHeader))
    return PacketError::kShorterThanHeader;
  const auto header = Load<PacketHeader>(packet);
  if (header.length != packet.size() || packet.size() > kMaxPacketBytes)
    return PacketError::kWrongLength;
  if (header.channel != Product::kFuture && header.channel != Product::kOptions)
    return PacketError::kBadHeader;
  if (header.kind > PacketKind::kHeartbeat) return PacketError::kBadHeader;

  auto rest = packet.subspan(sizeof(PacketHeader));
  for (int i = 0; i < header.msg_count; ++i) {
    if (rest.size() < sizeof(FeedMessageStart))
      return PacketError::kDoesNotFill;
    const auto start = Load<FeedMessageStart>(rest);
    const std::size_t size = SizeOf(start.type, header.kind);
    if (size == 0 || start.size != size) return PacketError::kBadMessage;
    if (HasSide(start.type) && start.other > IndexOf(Side::kAsk))
      return PacketError::kBadMessage;
    if (rest.size() < size) return PacketError::kDoesNotFill;
    rest = rest.subspan(size);
  }
  return rest.empty() ? PacketError::kNone : PacketError::kDoesNotFill;
}

}  // namespace strikeline
