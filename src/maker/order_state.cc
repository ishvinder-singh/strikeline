#include "maker/order_state.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

#include "base/check.h"
#include "base/types.h"
#include "protocol/order_messages.h"

namespace strikeline {
namespace {

constexpr std::uint8_t BitOf(Side side) {
  return side == Side::kBid ? QuoteEntry::kBidBit : QuoteEntry::kAskBit;
}

}  // namespace

OrderState::OrderState(std::size_t option_count)
    : sides_(2 * option_count), positions_(option_count + 1) {
  rejected_.reserve(2 * kMaxQuoteEntries);
}

void OrderState::QuoteSide::Add(const Change& change) {
  SL_CHECK(change_count < changes.size());
  changes[change_count] = change;
  ++change_count;
}

void OrderState::QuoteSide::RemoveFirst() {
  SL_CHECK(change_count > 0);
  std::copy(changes.begin() + 1,
            changes.begin() + static_cast<std::ptrdiff_t>(change_count),
            changes.begin());
  --change_count;
}

// Requests

void OrderState::OnMassQuoteSent(std::uint32_t seq,
                                 std::span<const QuoteEntry> entries) {
  Request request{.seq = seq,
                  .type = MessageType::kMassQuote,
                  .entry_count = entries.size(),
                  .entries = {}};
  for (std::size_t i = 0; i < entries.size(); ++i) {
    const QuoteEntry& entry = entries[i];
    request.entries[i] = {.instrument = entry.instrument, .sides = entry.sides};
    for (const Side side : kSides) {
      if ((entry.sides & BitOf(side)) == 0) continue;
      const bool is_bid = side == Side::kBid;
      QuoteSide& quote_side = SideOf(entry.instrument, side);
      quote_side.Add(
          {.seq = seq,
           .quote = {.price = is_bid ? entry.bid_price : entry.ask_price,
                     .qty = is_bid ? entry.bid_qty : entry.ask_qty}});
      ++quote_side.quote_changes;
    }
  }
  requests_.push_back(request);
}

void OrderState::OnDeleteAllSent(std::uint32_t seq) {
  for (QuoteSide& side : sides_) side.Add({.seq = seq, .quote = {}});
  requests_.push_back(
      {.seq = seq, .type = MessageType::kDeleteAllQuotes, .entries = {}});
  ++deletes_;
}

void OrderState::OnHedgeSent(std::uint32_t seq, ClientOrderId id, Side side,
                             Qty qty) {
  hedge_ = {.id = id, .side = side, .qty = qty};
  OnOtherSent(seq, MessageType::kNewOrder);
}

void OrderState::OnOtherSent(std::uint32_t seq, MessageType type) {
  requests_.push_back({.seq = seq, .type = type, .entries = {}});
}

void OrderState::Forget() {
  const Request& request = requests_.front();
  if (request.type == MessageType::kDeleteAllQuotes) {
    for (QuoteSide& side : sides_) side.RemoveFirst();
    --deletes_;
  }
  for (std::size_t i = 0; i < request.entry_count; ++i) {
    for (const Side side : kSides) {
      if ((request.entries[i].sides & BitOf(side)) == 0) continue;
      QuoteSide& quote_side = SideOf(request.entries[i].instrument, side);
      SL_CHECK(quote_side.changes[0].seq == request.seq);
      quote_side.RemoveFirst();
      --quote_side.quote_changes;
    }
  }
  requests_.pop_front();
}

// Responses

bool OrderState::OnLogonAck(const LogonAck& message) {
  // An exchange that has forgotten its sessions also begins its feed again with
  // the same numbers, and the feed handler would take all packets for old ones.
  if (is_logged_on_ || message.session_id <= session_) return false;
  is_logged_on_ = true;
  session_ = message.session_id;
  missing_fills_ = message.resent_fills;
  return true;
}

bool OrderState::OnMassQuoteAck(const MassQuoteAck& message,
                                std::span<const std::byte> statuses) {
  rejected_.clear();
  new_order_count_ = 0;
  if (!IsNext(message.request_seq)) return false;
  const Request& request = requests_.front();
  if (request.type != MessageType::kMassQuote ||
      request.entry_count != statuses.size()) {
    return false;
  }
  bool is_possible = true;
  OrderId next_order_id = message.first_order_id;
  for (std::size_t i = 0; i < request.entry_count; ++i) {
    const EntrySides& entry = request.entries[i];
    for (const Side side : kSides) {
      const QuoteStatus status =
          StatusOf(side, static_cast<std::uint8_t>(statuses[i]));
      const bool is_selected = (entry.sides & BitOf(side)) != 0;
      if (is_selected == (status == QuoteStatus::kNotSelected))
        is_possible = false;
      if (!is_selected) continue;
      QuoteSide& quote_side = SideOf(entry.instrument, side);
      if (status >= QuoteStatus::kWouldCross) {
        rejected_.push_back({.instrument = entry.instrument,
                             .side = side,
                             .price = quote_side.changes[0].quote.price});
      }
      if (!Answer(quote_side, status, next_order_id)) is_possible = false;
    }
  }
  new_order_count_ = next_order_id - message.first_order_id;
  Forget();
  return is_possible;
}

// Makes the first change the acknowledged quote, or the side empty.
bool OrderState::Answer(QuoteSide& side, QuoteStatus status,
                        OrderId& next_order_id) {
  const Quote before = side.acknowledged;
  const Quote wanted = side.changes[0].quote;
  switch (status) {
    case QuoteStatus::kNew:
      side.acknowledged = wanted;
      side.order_id = next_order_id;
      ++next_order_id;
      return wanted.qty > 0;
    case QuoteStatus::kKept:
      side.acknowledged = wanted;
      return wanted.qty > 0 && wanted.qty <= before.qty &&
             wanted.price == before.price;
    case QuoteStatus::kDeleted:
      side.acknowledged = {};
      return wanted.qty == 0;
    default:
      side.acknowledged = {};
      return status == QuoteStatus::kWouldCross ||
             status == QuoteStatus::kBadValue ||
             status == QuoteStatus::kNoCapacity;
  }
}

std::optional<MessageType> OrderState::OnAck(const Ack& message) {
  if (!IsNext(message.request_seq)) return std::nullopt;
  const MessageType answered = requests_.front().type;
  if (answered == MessageType::kMassQuote || answered == MessageType::kNewOrder)
    return std::nullopt;
  if (answered == MessageType::kDeleteAllQuotes) {
    for (QuoteSide& side : sides_) side.acknowledged = {};
  }
  Forget();
  return answered;
}

// The acknowledged quotes stay: the exchange has not touched them.
std::optional<MessageType> OrderState::OnReject(const Reject& message) {
  if (!IsNext(message.request_seq)) return std::nullopt;
  const MessageType answered = requests_.front().type;
  if (answered == MessageType::kNewOrder) hedge_ = {};
  Forget();
  return answered;
}

bool OrderState::OnOrderAck(const OrderAck& message) {
  if (!IsNext(message.request_seq) ||
      requests_.front().type != MessageType::kNewOrder ||
      message.client_order_id != hedge_.id ||
      message.status != OrderStatus::kAccepted) {
    return false;
  }
  hedge_.is_acknowledged = true;
  Forget();
  return true;
}

bool OrderState::OnOrderDone(const OrderDone& message) {
  const bool is_possible = hedge_.is_acknowledged &&
                           message.client_order_id == hedge_.id &&
                           message.unfilled_qty == hedge_.qty;
  if (is_possible) hedge_ = {};
  return is_possible;
}

bool OrderState::OnFill(const Fill& message) {
  const bool is_resent = (message.header.flags & kResent) != 0;
  const bool was_missing = is_resent && missing_fills_ > 0;
  if (was_missing) --missing_fills_;
  if (message.header.seq <= last_fill_seq_) {
    ++repeated_fills_;
    return true;
  }
  if (message.instrument >= positions_.size() || message.qty <= 0 ||
      (message.side != Side::kBid && message.side != Side::kAsk)) {
    return false;
  }
  last_fill_seq_ = message.header.seq;
  positions_[message.instrument] +=
      message.side == Side::kBid ? message.qty : -message.qty;
  if (is_resent) return was_missing;
  if (missing_fills_ > 0) return false;
  if (message.is_quote == 0) return TakeFromHedge(message);
  return message.instrument != kFutureId &&
         TakeFromQuote(SideOf(message.instrument, message.side), message);
}

bool OrderState::TakeFromHedge(const Fill& fill) {
  if (!hedge_.is_acknowledged || fill.client_order_id != hedge_.id ||
      fill.instrument != kFutureId || fill.side != hedge_.side ||
      fill.qty > hedge_.qty) {
    return false;
  }
  hedge_.qty -= fill.qty;
  if (hedge_.qty == 0) hedge_ = {};
  return true;
}

bool OrderState::TakeFromQuote(QuoteSide& side, const Fill& fill) {
  Quote& quote = side.acknowledged;
  if (quote.qty < fill.qty || side.order_id != fill.order_id) return false;
  quote.qty -= fill.qty;
  return quote.qty == fill.leaves_qty;
}

bool OrderState::OnQuotesDeleted(const QuotesDeleted& message) {
  for (QuoteSide& side : sides_) side.acknowledged = {};
  return message.product == Product::kOptions;
}

void OrderState::OnDisconnected() {
  for (QuoteSide& side : sides_) {
    side.acknowledged = {};
    side.quote_changes = 0;
    side.change_count = 0;
  }
  requests_.clear();
  deletes_ = 0;
  hedge_ = {};
  is_logged_on_ = false;
  missing_fills_ = 0;
}

// Quotes

OrderState::Quote OrderState::Latest(InstrumentId option, Side side) const {
  const QuoteSide& s = SideOf(option, side);
  return s.change_count == 0 ? s.acknowledged
                             : s.changes[s.change_count - 1].quote;
}

std::int64_t OrderState::WorstCase(InstrumentId option, Side side) const {
  const QuoteSide& s = SideOf(option, side);
  std::int64_t qty = s.acknowledged.qty;
  // Each of these could trade before the next one replaces it.
  for (std::size_t i = 0; i < s.change_count; ++i)
    qty += s.changes[i].quote.qty;
  return positions_[option] + (side == Side::kBid ? qty : -qty);
}

bool OrderState::HasQuotes() const {
  return std::ranges::any_of(sides_, [](const QuoteSide& side) {
    return side.acknowledged.qty > 0 || side.quote_changes > 0;
  });
}

bool OrderState::MayRest(InstrumentId option, Side side, Price price,
                         Qty open_qty) const {
  const QuoteSide& s = SideOf(option, side);
  const auto fits = [&](const Quote& quote) {
    return quote.price == price && quote.qty >= open_qty;
  };
  return fits(s.acknowledged) ||
         std::any_of(
             s.changes.begin(),
             s.changes.begin() + static_cast<std::ptrdiff_t>(s.change_count),
             [&](const Change& change) { return fits(change.quote); });
}

}  // namespace strikeline
