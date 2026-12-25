#ifndef STRIKELINE_PROTOCOL_ORDER_MESSAGES_H_
#define STRIKELINE_PROTOCOL_ORDER_MESSAGES_H_

#include <cstddef>
#include <cstdint>
#include <span>

#include "base/types.h"
#include "protocol/wire.h"

// Order entry over a byte stream. docs/protocol.md describes it for readers.

namespace strikeline {

inline constexpr std::uint16_t kProtocolVersion = 1;
inline constexpr std::size_t kMaxQuoteEntries = 64;

enum class MessageType : std::uint8_t {
  // From the client
  kLogon = 1,
  kHeartbeat = 2,
  kMassQuote = 3,
  kDeleteAllQuotes = 4,
  kNewOrder = 5,
  kSetProtection = 6,
  kReactivateQuotes = 7,
  // From the exchange
  kLogonAck = 65,
  kServerHeartbeat = 66,
  kAck = 67,
  kMassQuoteAck = 68,
  kReject = 69,
  kOrderAck = 70,
  kOrderDone = 71,
  kFill = 72,
  kQuotesDeleted = 73,
};

enum class RejectReason : std::uint8_t {
  kMalformed = 1,
  kNotLoggedOn = 2,
  kThrottled = 3,
  kUnknownInstrument = 4,
  kBadPrice = 5,
  kBadQuantity = 6,
  kQuotesBlocked = 7,
  kClientOrderIdNotAscending = 8,
  kCapacity = 9,
  kSequence = 10,
  kNotAllowed = 11,
};

// What happened to one side of a quote.
enum class QuoteStatus : std::uint8_t {
  kNotSelected = 0,
  kNew = 1,
  kKept = 2,  // same order, same priority
  kDeleted = 3,
  kWouldCross = 4,
  kBadValue = 5,
  kNoCapacity = 6,
};

enum class TimeInForce : std::uint8_t { kDay = 0, kImmediateOrCancel = 1 };
enum class OrderStatus : std::uint8_t { kAccepted = 0, kDeferred = 1 };
enum class DoneReason : std::uint8_t {
  kImmediateOrCancel = 1,
  kSelfTrade = 2,
};
enum class DeleteReason : std::uint8_t { kProtection = 1 };

// MessageHeader::flags
inline constexpr std::uint8_t kResent = 1;

struct MessageHeader {
  std::uint16_t length = 0;
  MessageType type{};
  std::uint8_t flags = 0;
  std::uint32_t seq = 0;
  std::uint64_t send_time_ns = 0;
};
static_assert(kIsWireFormat<MessageHeader, 16>);

// The header of a message of type M that has `length` bytes in total.
template <class M>
constexpr MessageHeader HeaderFor(std::uint32_t seq, std::uint64_t send_time_ns,
                                  std::size_t length = sizeof(M)) {
  return {.length = static_cast<std::uint16_t>(length),
          .type = M::kType,
          .seq = seq,
          .send_time_ns = send_time_ns};
}

struct Logon {
  static constexpr MessageType kType = MessageType::kLogon;
  MessageHeader header = {};
  std::uint32_t participant = 0;
  std::uint32_t last_fill_seq = 0;
  std::uint16_t version = kProtocolVersion;
  std::uint16_t zero = 0;
  std::uint32_t zero2 = 0;
};
static_assert(kIsWireFormat<Logon, 32>);

struct Heartbeat {
  static constexpr MessageType kType = MessageType::kHeartbeat;
  MessageHeader header = {};
};
static_assert(kIsWireFormat<Heartbeat, 16>);

struct ServerHeartbeat {
  static constexpr MessageType kType = MessageType::kServerHeartbeat;
  MessageHeader header = {};
};
static_assert(kIsWireFormat<ServerHeartbeat, 16>);

// Followed by `entry_count` times QuoteEntry.
struct MassQuote {
  static constexpr MessageType kType = MessageType::kMassQuote;
  MessageHeader header = {};
  Product product = Product::kOptions;
  std::uint8_t entry_count = 0;
  std::uint16_t zero = 0;
  std::uint32_t zero2 = 0;
};
static_assert(kIsWireFormat<MassQuote, 24>);

struct QuoteEntry {
  static constexpr std::uint8_t kBidBit = 1;
  static constexpr std::uint8_t kAskBit = 2;
  InstrumentId instrument = 0;
  std::uint8_t sides = 0;  // a side whose bit is not set stays as it is
  std::uint8_t zero = 0;
  Price bid_price = {};
  Qty bid_qty = 0;  // 0 deletes the side
  Price ask_price = {};
  Qty ask_qty = 0;
};
static_assert(kIsWireFormat<QuoteEntry, 20>);

struct DeleteAllQuotes {
  static constexpr MessageType kType = MessageType::kDeleteAllQuotes;
  MessageHeader header = {};
  Product product = Product::kOptions;
  std::uint8_t zero = 0;
  std::uint16_t zero2 = 0;
  std::uint32_t zero3 = 0;
};
static_assert(kIsWireFormat<DeleteAllQuotes, 24>);

struct NewOrder {
  static constexpr MessageType kType = MessageType::kNewOrder;
  MessageHeader header = {};
  ClientOrderId client_order_id = 0;
  Price price = {};
  Qty qty = 0;
  InstrumentId instrument = 0;
  Side side = Side::kBid;
  TimeInForce tif = TimeInForce::kDay;
  std::uint32_t zero = 0;
};
static_assert(kIsWireFormat<NewOrder, 40>);

// A window or a limit of 0 switches protection off.
struct SetProtection {
  static constexpr MessageType kType = MessageType::kSetProtection;
  MessageHeader header = {};
  std::uint64_t window_ns = 0;
  Qty volume_limit = 0;
  Product product = Product::kOptions;
  std::uint8_t zero = 0;
  std::uint16_t zero2 = 0;
};
static_assert(kIsWireFormat<SetProtection, 32>);

struct ReactivateQuotes {
  static constexpr MessageType kType = MessageType::kReactivateQuotes;
  MessageHeader header = {};
  Product product = Product::kOptions;
  std::uint8_t zero = 0;
  std::uint16_t zero2 = 0;
  std::uint32_t zero3 = 0;
};
static_assert(kIsWireFormat<ReactivateQuotes, 24>);

struct LogonAck {
  static constexpr MessageType kType = MessageType::kLogonAck;
  MessageHeader header = {};
  std::uint64_t throttle_window_ns = 0;
  std::uint32_t throttle_limit = 0;  // 0: no limit
  std::uint32_t reject_limit = 0;
  std::uint16_t epoch = 0;
  std::uint16_t max_quote_entries = 0;
  std::uint32_t session_id = 0;
  std::uint32_t resent_fills = 0;
  std::uint32_t window_used = 0;
};
static_assert(kIsWireFormat<LogonAck, 48>);

struct Ack {
  static constexpr MessageType kType = MessageType::kAck;
  MessageHeader header = {};
  std::uint32_t request_seq = 0;
  std::uint32_t count = 0;  // quotes deleted
};
static_assert(kIsWireFormat<Ack, 24>);

struct Reject {
  static constexpr MessageType kType = MessageType::kReject;
  MessageHeader header = {};
  std::uint32_t request_seq = 0;
  RejectReason reason{};
  std::uint8_t zero = 0;
  std::uint16_t zero2 = 0;
};
static_assert(kIsWireFormat<Reject, 24>);

// Followed by one status byte per entry and zeros up to a multiple of 8.
struct MassQuoteAck {
  static constexpr MessageType kType = MessageType::kMassQuoteAck;
  MessageHeader header = {};
  OrderId first_order_id = 0;  // 0 if no side has the status kNew
  std::uint32_t request_seq = 0;
  std::uint8_t entry_count = 0;
  std::uint8_t zero = 0;
  std::uint16_t zero2 = 0;
};
static_assert(kIsWireFormat<MassQuoteAck, 32>);

struct OrderAck {
  static constexpr MessageType kType = MessageType::kOrderAck;
  MessageHeader header = {};
  ClientOrderId client_order_id = 0;
  OrderId order_id = 0;  // 0 while deferred
  std::uint32_t request_seq = 0;
  OrderStatus status = OrderStatus::kAccepted;
  std::uint8_t zero = 0;
  std::uint16_t zero2 = 0;
};
static_assert(kIsWireFormat<OrderAck, 40>);

struct OrderDone {
  static constexpr MessageType kType = MessageType::kOrderDone;
  MessageHeader header = {};
  ClientOrderId client_order_id = 0;
  Qty unfilled_qty = 0;
  DoneReason reason{};
  std::uint8_t zero = 0;
  std::uint16_t zero2 = 0;
};
static_assert(kIsWireFormat<OrderDone, 32>);

struct Fill {
  static constexpr MessageType kType = MessageType::kFill;
  MessageHeader header = {};
  OrderId order_id = 0;               // the participant's own
  ClientOrderId client_order_id = 0;  // 0 for a quote
  TradeId trade_id = 0;
  Price price = {};
  Qty qty = 0;
  Qty leaves_qty = 0;
  InstrumentId instrument = 0;
  Side side = Side::kBid;  // the participant's own
  std::uint8_t is_quote = 0;
};
static_assert(kIsWireFormat<Fill, 56>);

struct QuotesDeleted {
  static constexpr MessageType kType = MessageType::kQuotesDeleted;
  MessageHeader header = {};
  std::uint32_t count = 0;
  Product product = Product::kOptions;
  DeleteReason reason = DeleteReason::kProtection;
  std::uint16_t zero = 0;
};
static_assert(kIsWireFormat<QuotesDeleted, 24>);

inline constexpr std::size_t kMaxMessageBytes =
    sizeof(MassQuote) + kMaxQuoteEntries * sizeof(QuoteEntry);

constexpr std::uint8_t PackStatus(QuoteStatus bid, QuoteStatus ask) {
  return static_cast<std::uint8_t>(static_cast<unsigned>(bid) |
                                   static_cast<unsigned>(ask) << 4);
}

constexpr QuoteStatus StatusOf(Side side, std::uint8_t packed) {
  return static_cast<QuoteStatus>(side == Side::kBid ? packed & 0xf
                                                     : packed >> 4);
}

// The bytes of a MassQuoteAck, whose status bytes are padded.
constexpr std::size_t MassQuoteAckLength(std::size_t entry_count) {
  return sizeof(MassQuoteAck) + (entry_count + 7) / 8 * 8;
}

enum class Sender : std::uint8_t { kClient, kExchange };

// Whether `sender` may send messages of this type.
[[nodiscard]] bool IsTypeOf(Sender sender, MessageType type);

// Whether a complete message of a known type has the length that its type and
// entry count demand.
[[nodiscard]] bool LengthFitsType(std::span<const std::byte> message);

}  // namespace strikeline

#endif  // STRIKELINE_PROTOCOL_ORDER_MESSAGES_H_
