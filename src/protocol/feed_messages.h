#ifndef STRIKELINE_PROTOCOL_FEED_MESSAGES_H_
#define STRIKELINE_PROTOCOL_FEED_MESSAGES_H_

#include <cstddef>
#include <cstdint>

#include "base/types.h"
#include "protocol/wire.h"

// The market data feed. docs/protocol.md describes it for readers.

namespace strikeline {

inline constexpr std::size_t kMaxPacketBytes = 1400;

// Each channel has two lines, which carry the same packets, and a stream of
// snapshots.
enum class FeedStream : std::uint8_t { kLineA, kLineB, kSnapshot };
inline constexpr std::size_t kFeedStreamCount = 3;

// Among the streams of both channels.
constexpr std::size_t IndexOf(Product channel, FeedStream stream) {
  return IndexOf(channel) * kFeedStreamCount + static_cast<std::size_t>(stream);
}

enum class PacketKind : std::uint8_t {
  kIncremental = 0,
  kSnapshot = 1,
  kHeartbeat = 2,
};

// PacketHeader::flags
inline constexpr std::uint8_t kLastPacket = 1;

struct PacketHeader {
  std::uint64_t seq = 0;
  std::uint64_t send_time_ns = 0;
  std::uint16_t epoch = 0;
  std::uint16_t length = 0;
  Product channel = Product::kFuture;
  PacketKind kind = PacketKind::kIncremental;
  std::uint8_t msg_count = 0;
  std::uint8_t flags = 0;
};
static_assert(kIsWireFormat<PacketHeader, 24>);

enum class FeedMessageType : std::uint8_t {
  kOrderAdd = 1,
  kOrderDelete = 2,
  kOrderReduce = 3,
  kOrderExecute = 4,
  kSnapshotBegin = 5,
  kSnapshotEnd = 6,
};

// Every message starts with its size and type.
struct FeedMessageStart {
  std::uint16_t size = 0;
  FeedMessageType type{};
  std::uint8_t other = 0;
};
static_assert(kIsWireFormat<FeedMessageStart, 4>);

struct OrderAdd {
  std::uint16_t size = 24;
  FeedMessageType type = FeedMessageType::kOrderAdd;
  Side side = Side::kBid;
  InstrumentId instrument = 0;
  std::uint16_t zero = 0;
  OrderId order_id = 0;
  Price price = {};
  Qty qty = 0;
};
static_assert(kIsWireFormat<OrderAdd, 24>);

struct OrderDelete {
  std::uint16_t size = 16;
  FeedMessageType type = FeedMessageType::kOrderDelete;
  Side side = Side::kBid;
  InstrumentId instrument = 0;
  std::uint16_t zero = 0;
  OrderId order_id = 0;
};
static_assert(kIsWireFormat<OrderDelete, 16>);

struct OrderReduce {
  std::uint16_t size = 24;
  FeedMessageType type = FeedMessageType::kOrderReduce;
  Side side = Side::kBid;
  InstrumentId instrument = 0;
  std::uint16_t zero = 0;
  OrderId order_id = 0;
  Qty new_qty = 0;
  std::uint32_t zero2 = 0;
};
static_assert(kIsWireFormat<OrderReduce, 24>);

struct OrderExecute {
  std::uint16_t size = 32;
  FeedMessageType type = FeedMessageType::kOrderExecute;
  Side side = Side::kBid;  // of the resting order
  InstrumentId instrument = 0;
  std::uint16_t zero = 0;
  OrderId order_id = 0;  // of the resting order
  TradeId trade_id = 0;
  Price price = {};
  Qty qty = 0;
};
static_assert(kIsWireFormat<OrderExecute, 32>);

struct SnapshotBegin {
  std::uint16_t size = 24;
  FeedMessageType type = FeedMessageType::kSnapshotBegin;
  std::uint8_t zero = 0;
  std::uint32_t order_count = 0;
  std::uint64_t last_seq = 0;
  std::uint64_t cycle = 0;
};
static_assert(kIsWireFormat<SnapshotBegin, 24>);

struct SnapshotEnd {
  std::uint16_t size = 24;
  FeedMessageType type = FeedMessageType::kSnapshotEnd;
  std::uint8_t zero = 0;
  std::uint32_t order_count = 0;
  std::uint64_t cycle = 0;
  std::uint64_t book_digest = 0;
};
static_assert(kIsWireFormat<SnapshotEnd, 24>);

}  // namespace strikeline

#endif  // STRIKELINE_PROTOCOL_FEED_MESSAGES_H_
