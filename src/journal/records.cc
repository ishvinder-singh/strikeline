#include "journal/records.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>

#include "base/types.h"
#include "journal/journal.h"

namespace strikeline {
namespace {

struct Field {
  std::string_view name;
  std::size_t offset;
  char format;  // in the language of Python's module "struct"
};

struct Layout {
  RecordType type;
  std::string_view name;
  std::size_t size;
  std::span<const Field> fields;
};

template <class T>
consteval char FormatOf() {
  if constexpr (std::is_enum_v<T>) {
    return FormatOf<std::underlying_type_t<T>>();
  } else if constexpr (std::is_same_v<T, Price>) {
    return FormatOf<std::int32_t>();
  } else if constexpr (std::is_same_v<T, double>) {
    return 'd';
  } else {
    static_assert(std::is_integral_v<T>);
    constexpr std::string_view kSigned = "bh?i???q";
    constexpr std::string_view kUnsigned = "BH?I???Q";
    return (std::is_signed_v<T> ? kSigned : kUnsigned)[sizeof(T) - 1];
  }
}

consteval std::size_t SizeOf(char format) {
  switch (format) {
    case 'b':
    case 'B':
      return 1;
    case 'h':
    case 'H':
      return 2;
    case 'i':
    case 'I':
      return 4;
    default:
      return 8;
  }
}

#define SL_FIELD(record, field) \
  Field { #field, offsetof(record, field), FormatOf<decltype(record::field)>() }

constexpr std::array kFutureMove = {SL_FIELD(FutureMove, old_value),
                                    SL_FIELD(FutureMove, new_value),
                                    SL_FIELD(FutureMove, packet)};
constexpr std::array kSurfaceChange = {SL_FIELD(SurfaceChange, factor)};
constexpr std::array kTraderOrder = {
    SL_FIELD(TraderOrder, participant), SL_FIELD(TraderOrder, price),
    SL_FIELD(TraderOrder, qty),         SL_FIELD(TraderOrder, instrument),
    SL_FIELD(TraderOrder, side),        SL_FIELD(TraderOrder, trader)};
constexpr std::array kRequest = {SL_FIELD(RequestHandled, participant),
                                 SL_FIELD(RequestHandled, seq),
                                 SL_FIELD(RequestHandled, window_used),
                                 SL_FIELD(RequestHandled, message_type),
                                 SL_FIELD(RequestHandled, reject_reason),
                                 SL_FIELD(RequestHandled, rejected_sides)};
constexpr std::array kQuoteChange = {
    SL_FIELD(QuoteChange, order_id),   SL_FIELD(QuoteChange, participant),
    SL_FIELD(QuoteChange, price),      SL_FIELD(QuoteChange, open_qty),
    SL_FIELD(QuoteChange, instrument), SL_FIELD(QuoteChange, side),
    SL_FIELD(QuoteChange, zero)};
constexpr std::array kMatch = {SL_FIELD(MatchMade, trade_id),
                               SL_FIELD(MatchMade, resting_participant),
                               SL_FIELD(MatchMade, incoming_participant),
                               SL_FIELD(MatchMade, price),
                               SL_FIELD(MatchMade, qty),
                               SL_FIELD(MatchMade, instrument),
                               SL_FIELD(MatchMade, incoming_side),
                               SL_FIELD(MatchMade, resting_is_quote),
                               SL_FIELD(MatchMade, zero)};
constexpr std::array kProtectionActed = {
    SL_FIELD(ProtectionActed, participant),
    SL_FIELD(ProtectionActed, deleted_quotes)};
constexpr std::array kConnectionChange = {
    SL_FIELD(ConnectionChange, participant),
    SL_FIELD(ConnectionChange, is_open)};
constexpr std::array kEpochStarted = {SL_FIELD(EpochStarted, epoch)};
constexpr std::array kPacketSent = {SL_FIELD(PacketSent, seq)};
constexpr std::array kPacketReceived = {
    SL_FIELD(PacketReceived, seq),    SL_FIELD(PacketReceived, channel),
    SL_FIELD(PacketReceived, stream), SL_FIELD(PacketReceived, kind),
    SL_FIELD(PacketReceived, zero),   SL_FIELD(PacketReceived, zero2)};
// The same for every ReceiverEvent.
constexpr std::array kReceiverEvent = {
    SL_FIELD(GapOpened, next_seq), SL_FIELD(GapOpened, epoch),
    SL_FIELD(GapOpened, channel), SL_FIELD(GapOpened, zero),
    SL_FIELD(GapOpened, zero2)};
constexpr std::array kAudit = {
    SL_FIELD(Audit, last_seq), SL_FIELD(Audit, digest), SL_FIELD(Audit, epoch),
    SL_FIELD(Audit, channel),  SL_FIELD(Audit, zero),   SL_FIELD(Audit, zero2)};
constexpr std::array kRepriced = {SL_FIELD(Repriced, packet),
                                  SL_FIELD(Repriced, future),
                                  SL_FIELD(Repriced, zero)};
constexpr std::array kPolicyRun = {
    SL_FIELD(PolicyRun, urgent),      SL_FIELD(PolicyRun, available),
    SL_FIELD(PolicyRun, messages),    SL_FIELD(PolicyRun, policy),
    SL_FIELD(PolicyRun, deletes_all), SL_FIELD(PolicyRun, zero)};
constexpr std::array kRequestSent = {
    SL_FIELD(RequestSent, packet),    SL_FIELD(RequestSent, seq),
    SL_FIELD(RequestSent, available), SL_FIELD(RequestSent, message_type),
    SL_FIELD(RequestSent, zero),      SL_FIELD(RequestSent, zero2),
    SL_FIELD(RequestSent, zero3)};
constexpr std::array kQuoteSent = {
    SL_FIELD(QuoteSent, seq),     SL_FIELD(QuoteSent, bid_price),
    SL_FIELD(QuoteSent, bid_qty), SL_FIELD(QuoteSent, ask_price),
    SL_FIELD(QuoteSent, ask_qty), SL_FIELD(QuoteSent, instrument),
    SL_FIELD(QuoteSent, sides),   SL_FIELD(QuoteSent, zero)};
constexpr std::array kResponseReceived = {
    SL_FIELD(ResponseReceived, seq),
    SL_FIELD(ResponseReceived, request_seq),
    SL_FIELD(ResponseReceived, position),
    SL_FIELD(ResponseReceived, instrument),
    SL_FIELD(ResponseReceived, message_type),
    SL_FIELD(ResponseReceived, code)};
constexpr std::array kMakerStateChange = {SL_FIELD(MakerStateChange, state)};
constexpr std::array kPriceBlocked = {
    SL_FIELD(PriceBlocked, value), SL_FIELD(PriceBlocked, price),
    SL_FIELD(PriceBlocked, instrument), SL_FIELD(PriceBlocked, side),
    SL_FIELD(PriceBlocked, zero)};
constexpr std::array kHedgeSent = {
    SL_FIELD(HedgeSent, net_delta), SL_FIELD(HedgeSent, price),
    SL_FIELD(HedgeSent, qty),       SL_FIELD(HedgeSent, side),
    SL_FIELD(HedgeSent, zero),      SL_FIELD(HedgeSent, zero2),
    SL_FIELD(HedgeSent, zero3)};
constexpr std::array kKillSwitch = {SL_FIELD(KillSwitch, reason)};
constexpr std::array kFitDone = {
    SL_FIELD(FitDone, future),  SL_FIELD(FitDone, error),
    SL_FIELD(FitDone, packet),  SL_FIELD(FitDone, doubtful_fits),
    SL_FIELD(FitDone, options), SL_FIELD(FitDone, expiry),
    SL_FIELD(FitDone, outcome)};
constexpr std::array kCurveAccepted = {
    SL_FIELD(CurveAccepted, a),     SL_FIELD(CurveAccepted, b),
    SL_FIELD(CurveAccepted, rho),   SL_FIELD(CurveAccepted, m),
    SL_FIELD(CurveAccepted, sigma), SL_FIELD(CurveAccepted, expiry)};
constexpr std::array kFitPoint = {
    SL_FIELD(FitPoint, k), SL_FIELD(FitPoint, variance),
    SL_FIELD(FitPoint, weight), SL_FIELD(FitPoint, expiry)};
constexpr std::array kPacketTiming = {SL_FIELD(PacketTiming, seq),
                                      SL_FIELD(PacketTiming, due),
                                      SL_FIELD(PacketTiming, sending)};
constexpr std::array kReactionTiming = {
    SL_FIELD(ReactionTiming, packet),       SL_FIELD(ReactionTiming, priced),
    SL_FIELD(ReactionTiming, first_sent),   SL_FIELD(ReactionTiming, last_sent),
    SL_FIELD(ReactionTiming, last_request), SL_FIELD(ReactionTiming, messages),
    SL_FIELD(ReactionTiming, zero)};
constexpr std::array kLosses = {
    SL_FIELD(Losses, records), SL_FIELD(Losses, wire_log_entries),
    SL_FIELD(Losses, packets_dropped), SL_FIELD(Losses, packets_not_sent)};
constexpr std::array kFeedReceived = {
    SL_FIELD(FeedReceived, receiver), SL_FIELD(FeedReceived, seen),
    SL_FIELD(FeedReceived, received), SL_FIELD(FeedReceived, rejected),
    SL_FIELD(FeedReceived, unread),   SL_FIELD(FeedReceived, dropped)};
#undef SL_FIELD

template <class Body>
consteval Layout LayoutOf(std::string_view name,
                          std::span<const Field> fields) {
  return {Body::kType, name, sizeof(Body), fields};
}

constexpr std::array kLayouts = {
    LayoutOf<FutureMove>("FutureMove", kFutureMove),
    LayoutOf<SurfaceChange>("SurfaceChange", kSurfaceChange),
    LayoutOf<TraderOrder>("TraderOrder", kTraderOrder),
    LayoutOf<RequestHandled>("RequestHandled", kRequest),
    LayoutOf<QuoteChange>("QuoteChange", kQuoteChange),
    LayoutOf<MatchMade>("MatchMade", kMatch),
    LayoutOf<ProtectionActed>("ProtectionActed", kProtectionActed),
    LayoutOf<ConnectionChange>("ConnectionChange", kConnectionChange),
    LayoutOf<EpochStarted>("EpochStarted", kEpochStarted),
    LayoutOf<PacketSent>("PacketSent", kPacketSent),
    LayoutOf<PacketReceived>("PacketReceived", kPacketReceived),
    LayoutOf<GapOpened>("GapOpened", kReceiverEvent),
    LayoutOf<GapClosed>("GapClosed", kReceiverEvent),
    LayoutOf<SilenceStarted>("SilenceStarted", kReceiverEvent),
    LayoutOf<SnapshotInstalled>("SnapshotInstalled", kReceiverEvent),
    LayoutOf<Audit>("Audit", kAudit),
    LayoutOf<Repriced>("Repriced", kRepriced),
    LayoutOf<PolicyRun>("PolicyRun", kPolicyRun),
    LayoutOf<RequestSent>("RequestSent", kRequestSent),
    LayoutOf<QuoteSent>("QuoteSent", kQuoteSent),
    LayoutOf<ResponseReceived>("ResponseReceived", kResponseReceived),
    LayoutOf<MakerStateChange>("MakerStateChange", kMakerStateChange),
    LayoutOf<PriceBlocked>("PriceBlocked", kPriceBlocked),
    LayoutOf<HedgeSent>("HedgeSent", kHedgeSent),
    LayoutOf<KillSwitch>("KillSwitch", kKillSwitch),
    LayoutOf<FitDone>("FitDone", kFitDone),
    LayoutOf<CurveAccepted>("CurveAccepted", kCurveAccepted),
    LayoutOf<FitPoint>("FitPoint", kFitPoint),
    LayoutOf<PacketTiming>("PacketTiming", kPacketTiming),
    LayoutOf<ReactionTiming>("ReactionTiming", kReactionTiming),
    LayoutOf<Losses>("Losses", kLosses),
    LayoutOf<FeedReceived>("FeedReceived", kFeedReceived)};

// Whether the fields cover the record from its first byte to its last: none is
// missing here, and the compiler has added no padding.
consteval bool HasNoHole(const Layout& layout) {
  std::size_t end = 0;
  for (const Field& field : layout.fields) {
    if (field.offset != end) return false;
    end += SizeOf(field.format);
  }
  return end == layout.size && end <= Record::kBodyBytes;
}
static_assert(std::ranges::all_of(kLayouts, HasNoHole));

constexpr std::array<std::string_view, kActorCount> kActorNames = {
    "world", "exchange", "hot path", "fit path"};

template <class T>
std::string Format(std::span<const std::byte> bytes) {
  T value{};
  std::memcpy(&value, bytes.data(), sizeof(T));
  std::array<char, 32> text{};
  const auto [end, error] =
      std::to_chars(text.data(), text.data() + text.size(), value);
  return {text.data(), end};
}

std::string FormatValue(char format, std::span<const std::byte> bytes) {
  switch (format) {
    case 'B':
      return Format<std::uint8_t>(bytes);
    case 'H':
      return Format<std::uint16_t>(bytes);
    case 'i':
      return Format<std::int32_t>(bytes);
    case 'I':
      return Format<std::uint32_t>(bytes);
    case 'q':
      return Format<std::int64_t>(bytes);
    case 'Q':
      return Format<std::uint64_t>(bytes);
    case 'd':
      return Format<double>(bytes);
    default:
      return "?";
  }
}

bool IsReserved(const Field& field) { return field.name.starts_with("zero"); }

std::string Quote(std::string_view text) {
  return '"' + std::string(text) + '"';
}

// Null for an unknown type.
const Layout* FindLayout(RecordType type) {
  for (const Layout& layout : kLayouts) {
    if (layout.type == type) return &layout;
  }
  return nullptr;
}

}  // namespace

std::string_view NameOf(RecordType type) {
  const Layout* const layout = FindLayout(type);
  return layout == nullptr ? "unknown" : layout->name;
}

std::string Describe(const Record& record) {
  const auto actor = static_cast<std::size_t>(record.actor);
  std::string text = std::to_string(record.time) + " ";
  text += actor >= 1 && actor <= kActorCount
              ? std::string(kActorNames[actor - 1])
              : "actor " + std::to_string(actor);
  text += " #" + std::to_string(record.number) + " ";
  const Layout* const layout = FindLayout(record.type);
  if (layout == nullptr) {
    return text + "type " +
           std::to_string(static_cast<std::uint16_t>(record.type));
  }
  text += layout->name;
  for (const Field& field : layout->fields) {
    if (IsReserved(field)) continue;
    text +=
        " " + std::string(field.name) + "=" +
        FormatValue(field.format, std::span(record.body).subspan(field.offset));
  }
  return text;
}

std::string JournalFormat() {
  std::string text =
      "{\n  \"version\": " + std::to_string(JournalHeader::kVersion) +
      ",\n  \"magic\": " + Quote(JournalHeader::kMagic) +
      ",\n  \"header\": " + Quote(JournalHeader::kFormat) +
      ",\n  \"record\": \"<qHHI48s\",\n  \"actors\": {";
  for (std::size_t i = 0; i < kActorCount; ++i) {
    text += (i == 0 ? "" : ", ") + Quote(std::to_string(i + 1)) + ": " +
            Quote(kActorNames[i]);
  }
  text += "},\n  \"records\": {";
  for (const Layout& layout : kLayouts) {
    text += &layout == kLayouts.data() ? "\n" : ",\n";
    text += "    " +
            Quote(std::to_string(static_cast<std::uint16_t>(layout.type))) +
            ": {\"name\": " + Quote(layout.name) + ", \"fields\": [";
    bool first = true;
    for (const Field& field : layout.fields) {
      if (IsReserved(field)) continue;
      text += (first ? "[" : ", [") + Quote(field.name) + ", " +
              Quote(std::string(1, field.format)) + ", " +
              std::to_string(field.offset) + "]";
      first = false;
    }
    text += "]}";
  }
  return text + "\n  }\n}\n";
}

}  // namespace strikeline
