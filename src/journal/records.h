#ifndef STRIKELINE_JOURNAL_RECORDS_H_
#define STRIKELINE_JOURNAL_RECORDS_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>

#include "base/time.h"
#include "base/types.h"

// What a journal can record. The table in records.cc names every field, for
// people and for the reader in Python.

namespace strikeline {

// Both take two bytes in a file.
// NOLINTNEXTLINE(performance-enum-size)
enum class RecordType : std::uint16_t {
  kFutureMove = 1,
  kSurfaceChange = 2,
  kTraderOrder = 3,
  kRequest = 10,
  kQuoteChange = 11,
  kMatch = 12,
  kProtectionActed = 13,
  kConnectionChange = 14,
  kEpochStarted = 15,
  kPacketSent = 20,
  kPacketReceived = 21,
  kGapOpened = 22,
  kGapClosed = 23,
  kSilence = 24,
  kSnapshotInstalled = 25,
  kAudit = 26,
  kRepriced = 30,
  kPolicyRun = 31,
  kRequestSent = 32,
  kQuoteSent = 33,
  kResponseReceived = 34,
  kMakerStateChange = 35,
  kPriceBlocked = 36,
  kHedgeSent = 37,
  kKillSwitch = 38,
  kFitDone = 50,
  kCurveAccepted = 51,
  kFitPoint = 52,
  // Only in journals of the live programs
  kPacketTiming = 40,
  kReactionTiming = 41,
  kLosses = 42,
  kFeedReceived = 43,
};

// NOLINTNEXTLINE(performance-enum-size)
enum class Actor : std::uint16_t {
  kWorld = 1,  // prices and traders
  kExchange = 2,
  kHotPath = 3,  // of the market maker: receives the future's feed
  kFitPath = 4,  // of the market maker: receives the options' feed
};
inline constexpr std::size_t kActorCount = 4;

struct Record {
  static constexpr std::size_t kBodyBytes = 48;

  TimeNs time = 0;
  RecordType type{};
  Actor actor{};
  std::uint32_t number = 0;  // counts the records of the actor
  std::array<std::byte, kBodyBytes> body{};
};
static_assert(sizeof(Record) == 64 &&
              std::has_unique_object_representations_v<Record>);

template <class Body>
Record MakeRecord(TimeNs time, Actor actor, const Body& body) {
  static_assert(sizeof(Body) <= Record::kBodyBytes &&
                std::is_trivially_copyable_v<Body>);
  Record record{.time = time, .type = Body::kType, .actor = actor};
  std::memcpy(record.body.data(), &body, sizeof(Body));
  return record;
}

// `record` must have the type of Body.
template <class Body>
Body BodyOf(const Record& record) {
  Body body;
  std::memcpy(&body, record.body.data(), sizeof(Body));
  return body;
}

// The world

struct FutureMove {
  static constexpr RecordType kType = RecordType::kFutureMove;
  Price old_value = {};
  Price new_value = {};
  std::uint64_t packet = 0;  // that announced it
};

struct SurfaceChange {
  static constexpr RecordType kType = RecordType::kSurfaceChange;
  double factor = 0;  // of all variances
};

enum class TraderKind : std::uint8_t { kOrdinary = 1, kSniper = 2 };

struct TraderOrder {
  static constexpr RecordType kType = RecordType::kTraderOrder;
  std::uint32_t participant = 0;
  Price price = {};
  Qty qty = 0;
  InstrumentId instrument = 0;
  Side side = Side::kBid;
  TraderKind trader = TraderKind::kOrdinary;
};

// The exchange

// A message of a participant that is logged on, or an order of a trader in the
// exchange's process. What it caused follows.
struct RequestHandled {
  static constexpr RecordType kType = RecordType::kRequest;
  std::uint32_t participant = 0;
  std::uint32_t seq = 0;           // of the client's message
  std::uint32_t window_used = 0;   // requests that count against the limit
  std::uint8_t message_type = 0;   // as on the wire
  std::uint8_t reject_reason = 0;  // as on the wire, 0 if not rejected
  // Of a mass quote that is not rejected as a whole
  std::uint16_t rejected_sides = 0;
};

// One side of a quote of a participant who logs on. There is no record per side
// when all its quotes go at once: with a DeleteAllQuotes that is not rejected,
// when protection acts, when the connection ends, and when an epoch starts.
struct QuoteChange {
  static constexpr RecordType kType = RecordType::kQuoteChange;
  OrderId order_id = 0;  // 0: the side is empty now
  std::uint32_t participant = 0;
  Price price = {};
  Qty open_qty = 0;
  InstrumentId instrument = 0;
  Side side = Side::kBid;
  std::uint8_t zero = 0;
};

struct MatchMade {
  static constexpr RecordType kType = RecordType::kMatch;
  TradeId trade_id = 0;
  std::uint32_t resting_participant = 0;
  std::uint32_t incoming_participant = 0;
  Price price = {};
  Qty qty = 0;
  InstrumentId instrument = 0;
  Side incoming_side = Side::kBid;
  std::uint8_t resting_is_quote = 0;
  std::uint32_t zero = 0;
};

struct ProtectionActed {
  static constexpr RecordType kType = RecordType::kProtectionActed;
  std::uint32_t participant = 0;
  std::uint32_t deleted_quotes = 0;
};

// A participant has logged on, or its connection has ended.
struct ConnectionChange {
  static constexpr RecordType kType = RecordType::kConnectionChange;
  std::uint32_t participant = 0;
  std::uint32_t is_open = 0;
};

struct EpochStarted {
  static constexpr RecordType kType = RecordType::kEpochStarted;
  std::uint32_t epoch = 0;
};

// The feed

// Only of the future's channel, whose packets the market maker reacts to.
struct PacketSent {
  static constexpr RecordType kType = RecordType::kPacketSent;
  std::uint64_t seq = 0;
};

struct PacketReceived {
  static constexpr RecordType kType = RecordType::kPacketReceived;
  std::uint64_t seq = 0;
  Product channel{};
  std::uint8_t stream = 0;  // 0 line A, 1 line B, 2 snapshots
  std::uint8_t kind = 0;    // as on the wire
  std::uint8_t zero = 0;
  std::uint32_t zero2 = 0;
};

// Something that happened to a receiver's book. `next_seq` is the packet that
// the book needs next, after the event.
template <RecordType kRecordType>
struct ReceiverEvent {
  static constexpr RecordType kType = kRecordType;
  std::uint64_t next_seq = 0;
  std::uint32_t epoch = 0;
  Product channel{};
  std::uint8_t zero = 0;
  std::uint16_t zero2 = 0;
};
using GapOpened = ReceiverEvent<RecordType::kGapOpened>;
using GapClosed = ReceiverEvent<RecordType::kGapClosed>;
using SilenceStarted = ReceiverEvent<RecordType::kSilence>;
using SnapshotInstalled = ReceiverEvent<RecordType::kSnapshotInstalled>;

// A receiver has compared its book with a snapshot of the same moment.
struct Audit {
  static constexpr RecordType kType = RecordType::kAudit;
  std::uint64_t last_seq = 0;  // the last packet in the book
  std::uint64_t digest = 0;    // of the receiver's book
  std::uint32_t epoch = 0;
  Product channel{};
  std::uint8_t zero = 0;
  std::uint16_t zero2 = 0;
};

// The market maker

// All options have new values.
struct Repriced {
  static constexpr RecordType kType = RecordType::kRepriced;
  std::uint64_t packet = 0;  // the last one of the future's feed
  Price future = {};
  std::uint32_t zero = 0;
};

// The quoting policy found something to change.
struct PolicyRun {
  static constexpr RecordType kType = RecordType::kPolicyRun;
  std::uint32_t urgent = 0;     // instruments with a quote that loses money
  std::uint32_t available = 0;  // messages that the limit allows, before
  std::uint32_t messages = 0;   // that this run sends
  std::uint8_t policy = 0;      // position among the names of the policies
  std::uint8_t deletes_all = 0;
  std::uint16_t zero = 0;
};

struct RequestSent {
  static constexpr RecordType kType = RecordType::kRequestSent;
  std::uint64_t packet = 0;  // the last one of the future's feed
  std::uint32_t seq = 0;
  std::uint32_t available = 0;    // messages that the limit allows, after it
  std::uint8_t message_type = 0;  // as on the wire
  std::uint8_t zero = 0;
  std::uint16_t zero2 = 0;
  std::uint32_t zero3 = 0;
};

// One entry of a mass quote.
struct QuoteSent {
  static constexpr RecordType kType = RecordType::kQuoteSent;
  std::uint32_t seq = 0;  // of the message
  Price bid_price = {};
  Qty bid_qty = 0;
  Price ask_price = {};
  Qty ask_qty = 0;
  InstrumentId instrument = 0;
  std::uint8_t sides = 0;  // as on the wire
  std::uint8_t zero = 0;
};

struct ResponseReceived {
  static constexpr RecordType kType = RecordType::kResponseReceived;
  std::uint32_t seq = 0;          // of the message
  std::uint32_t request_seq = 0;  // 0: belongs to no request
  std::int32_t position = 0;      // in the instrument, after a fill
  InstrumentId instrument = 0;    // of a fill
  std::uint8_t message_type = 0;  // as on the wire
  std::uint8_t code = 0;          // reason of a rejection, as on the wire
};

struct MakerStateChange {
  static constexpr RecordType kType = RecordType::kMakerStateChange;
  std::uint32_t state = 0;  // see MakerState
};

// A price was too far from the option's value, which kills the market maker.
struct PriceBlocked {
  static constexpr RecordType kType = RecordType::kPriceBlocked;
  double value = 0;
  Price price = {};
  InstrumentId instrument = 0;
  Side side = Side::kBid;
  std::uint8_t zero = 0;
};

struct HedgeSent {
  static constexpr RecordType kType = RecordType::kHedgeSent;
  double net_delta = 0;  // before the hedge
  Price price = {};
  Qty qty = 0;
  Side side = Side::kBid;
  std::uint8_t zero = 0;
  std::uint16_t zero2 = 0;
  std::uint32_t zero3 = 0;
};

struct KillSwitch {
  static constexpr RecordType kType = RecordType::kKillSwitch;
  std::uint32_t reason = 0;  // see KillReason
};

enum class FitOutcome : std::uint8_t {
  kAccepted,
  kTooFewOptions,
  kButterflyArbitrage,
  kCalendarArbitrage,
};

// The volatility of an expiry has been derived from the options' prices, or
// could not be.
struct FitDone {
  static constexpr RecordType kType = RecordType::kFitDone;
  double future = 0;         // its price according to the options, 0: unknown
  double error = 0;          // weighted mean square of the variance's errors
  std::uint64_t packet = 0;  // the last one of the options' feed
  // So many fits until now may have taken own quotes for those of others.
  std::uint32_t doubtful_fits = 0;
  std::uint16_t options = 0;  // that the fit used
  std::uint8_t expiry = 0;
  FitOutcome outcome{};
};

// An option that the fit of the last FitDone record has used.
struct FitPoint {
  static constexpr RecordType kType = RecordType::kFitPoint;
  double k = 0;         // ln(strike / future)
  double variance = 0;  // until the expiry, according to the option's price
  double weight = 0;
  std::uint64_t expiry = 0;
};

// The parameters of the SVI curve that the market maker now uses.
struct CurveAccepted {
  static constexpr RecordType kType = RecordType::kCurveAccepted;
  double a = 0;
  double b = 0;
  double rho = 0;
  double m = 0;
  double sigma = 0;
  std::uint64_t expiry = 0;
};

// The live programs. The clock is that of the process, read when it happened.
// The time of all other records is that of the event which caused them.

// An incremental packet of the future's channel leaves on line A.
struct PacketTiming {
  static constexpr RecordType kType = RecordType::kPacketTiming;
  std::uint64_t seq = 0;
  TimeNs due = 0;      // when its cause should have happened
  TimeNs sending = 0;  // just before the call that sends it
};

// The market maker has protected itself after a packet of the future's feed:
// with a deletion of all quotes, or with the messages that replace quotes which
// lose money. The record's time is that of the packet's arrival. The others
// count from there, in nanoseconds.
struct ReactionTiming {
  static constexpr RecordType kType = RecordType::kReactionTiming;
  std::uint64_t packet = 0;
  std::uint32_t priced = 0;        // all options have new values
  std::uint32_t first_sent = 0;    // the call for the first message returned
  std::uint32_t last_sent = 0;     // the same for the last one
  std::uint32_t last_request = 0;  // the number of that message
  std::uint32_t messages = 0;
  std::uint32_t zero = 0;
};

enum class ReceiverKind : std::uint8_t {
  kKernelSockets = 0,
  kAfXdpCopy = 1,  // the kernel copies each packet
  kAfXdpZeroCopy = 2,
  // Also with a copy, and the kernel runs the filter, because the driver of the
  // network card cannot.
  kAfXdpGeneric = 3,
};

// How the hot path has received the packets of the future's feed. With AF_XDP,
// `seen` should be the sum of the four numbers after it. It is higher if
// packets came to another queue of the network card than the first.
struct FeedReceived {
  static constexpr RecordType kType = RecordType::kFeedReceived;
  std::uint64_t receiver = 0;  // ReceiverKind
  std::uint64_t seen = 0;      // by the filter, on all queues
  std::uint64_t received = 0;  // by the hot path
  std::uint64_t rejected = 0;  // because they were damaged
  std::uint64_t unread = 0;    // at the end
  std::uint64_t dropped = 0;   // by the kernel, for lack of room
};

// The last record of a process that has ended in order.
struct Losses {
  static constexpr RecordType kType = RecordType::kLosses;
  std::uint64_t records = 0;           // that found no room in a ring
  std::uint64_t wire_log_entries = 0;  // the same
  std::uint64_t packets_dropped = 0;   // by the kernel, for lack of room
  std::uint64_t packets_not_sent = 0;  // that the kernel did not take
};

// Like "MatchMade".
std::string_view NameOf(RecordType type);

// Like "1500000 exchange #3 MatchMade trade_id=1 ...".
std::string Describe(const Record& record);

// All record types, actors and the file header as JSON, for readers in other
// languages.
std::string JournalFormat();

}  // namespace strikeline

#endif  // STRIKELINE_JOURNAL_RECORDS_H_
