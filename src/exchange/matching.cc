#include "exchange/matching.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>

#include "base/check.h"
#include "base/types.h"
#include "book/order_book.h"
#include "exchange/exchange_config.h"
#include "exchange/feed_publisher.h"
#include "journal/records.h"
#include "protocol/feed_messages.h"
#include "protocol/order_messages.h"

namespace strikeline {
namespace {

// Whether an order at `price` may trade with one that rests on the other side.
bool Crosses(Side side, Price price, Price resting) {
  return !IsBetter(Opposite(side), price, resting);
}

}  // namespace

Matching::Matching(const ExchangeConfig& config, FeedPublisher& future_feed,
                   FeedPublisher& options_feed, std::vector<Record>& journal)
    : option_count_(config.option_count),
      participant_count_(config.participants.size()),
      future_feed_(future_feed),
      options_feed_(options_feed),
      journal_(journal),
      future_(kFutureId, 1, config.max_resting_orders),
      options_(1, option_count_, config.max_resting_orders),
      quotes_(participant_count_ * option_count_) {
  SL_CHECK(option_count_ >= 1 && option_count_ <= kMaxOptions);
  SL_CHECK(config.max_resting_orders <= kMaxRestingOrders);
  for (std::vector<Owner>& owners : owners_)
    owners.resize(config.max_resting_orders);
  for (std::size_t i = 0; i < participant_count_; ++i)
    quotes_are_journaled_[i] = config.participants[i].may_log_on;
  trades_.reserve(config.max_resting_orders);
  doomed_.reserve(config.max_resting_orders);
}

void Matching::Restart(std::uint16_t epoch) {
  SL_CHECK(epoch >= 1);
  future_.Clear();
  options_.Clear();
  quotes_.assign(quotes_.size(), {});
  future_orders_ = {};
  next_order_id_ = (OrderId{epoch} - 1) * (OrderId{1} << 40) + 1;
  next_trade_id_ = next_order_id_;
}

bool Matching::CouldTrade(InstrumentId instrument, Side side,
                          Price price) const {
  const OrderBook& book = BookOf(instrument);
  const OrderBook::Slot best = book.Front(instrument, Opposite(side));
  return best != OrderBook::kNoSlot &&
         Crosses(side, price, book.order(best).price);
}

Matching::Entered Matching::EnterOrder(ParticipantId participant,
                                       const NewOrder& order) {
  trades_.clear();
  const Incoming incoming{.instrument = order.instrument,
                          .side = order.side,
                          .price = order.price,
                          .id = next_order_id_++,
                          .owner = {.participant = participant,
                                    .client_order_id = order.client_order_id}};
  Entered result{.order_id = incoming.id};
  Qty open = order.qty;
  if (!Match(incoming, open)) {
    result.done = DoneReason::kSelfTrade;
  } else if (open > 0 && order.tif == TimeInForce::kImmediateOrCancel) {
    result.done = DoneReason::kImmediateOrCancel;
  } else if (open > 0) {
    Rest(incoming, open);
  }
  if (result.done) result.unfilled_qty = open;
  if (order.instrument == kFutureId) RestoreFuture();
  return result;
}

bool Matching::Match(const Incoming& order, Qty& qty) {
  OrderBook& book = BookOf(order.instrument);
  while (qty > 0 && CouldTrade(order.instrument, order.side, order.price)) {
    const OrderBook::Slot slot =
        book.Front(order.instrument, Opposite(order.side));
    const Order resting = book.order(slot);
    const Owner owner = OwnerOf(order.instrument, slot);
    if (owner.participant == order.owner.participant) return false;

    const Qty traded = std::min(qty, resting.qty);
    qty -= traded;
    SL_CHECK(book.Execute(resting.id, traded) == BookError::kNone);
    if (owner.is_quote && traded == resting.qty)
      QuoteOf(owner.participant, resting.instrument, resting.side) = 0;

    const Trade trade{
        .id = next_trade_id_++,
        .instrument = order.instrument,
        .price = resting.price,
        .qty = traded,
        .resting = {.participant = owner.participant,
                    .is_quote = owner.is_quote,
                    .side = resting.side,
                    .order_id = resting.id,
                    .client_order_id = owner.client_order_id,
                    .leaves_qty = resting.qty - traded},
        .incoming = {.participant = order.owner.participant,
                     .side = order.side,
                     .order_id = order.id,
                     .client_order_id = order.owner.client_order_id,
                     .leaves_qty = qty}};
    trades_.push_back(trade);
    FeedOf(order.instrument)
        .Add(OrderExecute{.side = resting.side,
                          .instrument = resting.instrument,
                          .order_id = resting.id,
                          .trade_id = trade.id,
                          .price = trade.price,
                          .qty = traded});
    journal_.push_back(MakeRecord(
        0, Actor::kExchange,
        MatchMade{.trade_id = trade.id,
                  .resting_participant = owner.participant,
                  .incoming_participant = order.owner.participant,
                  .price = trade.price,
                  .qty = traded,
                  .instrument = order.instrument,
                  .incoming_side = order.side,
                  .resting_is_quote =
                      owner.is_quote ? std::uint8_t{1} : std::uint8_t{0}}));
    if (owner.is_quote)
      JournalQuote(owner.participant, resting.instrument, resting.side);
  }
  return true;
}

void Matching::Rest(const Incoming& order, Qty qty) {
  OrderBook& book = BookOf(order.instrument);
  SL_CHECK(book.Add({.id = order.id,
                     .instrument = order.instrument,
                     .side = order.side,
                     .price = order.price,
                     .qty = qty}) == BookError::kNone);
  OwnerOf(order.instrument, book.Find(order.id)) = order.owner;
  FeedOf(order.instrument)
      .Add(OrderAdd{.side = order.side,
                    .instrument = order.instrument,
                    .order_id = order.id,
                    .price = order.price,
                    .qty = qty});
}

void Matching::Delete(OrderBook& book, OrderId id) {
  const Order order = book.order(book.Find(id));
  SL_CHECK(book.Delete(id) == BookError::kNone);
  FeedOf(order.instrument)
      .Add(OrderDelete{
          .side = order.side, .instrument = order.instrument, .order_id = id});
}

std::uint8_t Matching::EnterQuote(ParticipantId participant,
                                  const QuoteEntry& entry) {
  struct NewQuote {
    Price price;
    Qty qty = 0;
    QuoteStatus status = QuoteStatus::kNotSelected;
  };
  const auto wanted = [&entry](std::uint8_t side_bit, Qty qty) {
    if ((entry.sides & side_bit) == 0) return QuoteStatus::kNotSelected;
    return qty == 0 ? QuoteStatus::kDeleted : QuoteStatus::kNew;
  };
  std::array<NewQuote, 2> quotes = {
      {{entry.bid_price, entry.bid_qty,
        wanted(QuoteEntry::kBidBit, entry.bid_qty)},
       {entry.ask_price, entry.ask_qty,
        wanted(QuoteEntry::kAskBit, entry.ask_qty)}}};
  auto& [bid, ask] = quotes;
  const bool crossed = bid.status == QuoteStatus::kNew &&
                       ask.status == QuoteStatus::kNew &&
                       bid.price >= ask.price;

  // Old quotes leave on both sides before a new one enters.
  std::array<bool, 2> had_quote{};
  for (const Side side : kSides) {
    NewQuote& quote = quotes[IndexOf(side)];
    const OrderId old = QuoteOf(participant, entry.instrument, side);
    had_quote[IndexOf(side)] = old != 0;
    if (quote.status == QuoteStatus::kNew) {
      if (crossed || !IsValidPrice(entry.instrument, quote.price) ||
          !IsValidQty(quote.qty)) {
        quote.status = QuoteStatus::kBadValue;
      } else if (KeepsPriority(old, quote.price, quote.qty)) {
        quote.status = QuoteStatus::kKept;
      }
    }
    if (old != 0 && quote.status != QuoteStatus::kNotSelected &&
        quote.status != QuoteStatus::kKept) {
      Delete(options_, old);
      QuoteOf(participant, entry.instrument, side) = 0;
    }
  }

  for (const Side side : kSides) {
    NewQuote& quote = quotes[IndexOf(side)];
    OrderId& id = QuoteOf(participant, entry.instrument, side);
    bool changed = had_quote[IndexOf(side)];
    if (quote.status == QuoteStatus::kNotSelected) {
      changed = false;
    } else if (quote.status == QuoteStatus::kKept) {
      changed = options_.order(options_.Find(id)).qty > quote.qty;
      if (changed) {
        SL_CHECK(options_.Reduce(id, quote.qty) == BookError::kNone);
        options_feed_.Add(OrderReduce{.side = side,
                                      .instrument = entry.instrument,
                                      .order_id = id,
                                      .new_qty = quote.qty});
      }
    } else if (quote.status == QuoteStatus::kNew) {
      if (CouldTrade(entry.instrument, side, quote.price)) {
        quote.status = QuoteStatus::kWouldCross;
      } else if (!HasRoom(entry.instrument, side, quote.price)) {
        quote.status = QuoteStatus::kNoCapacity;
      } else {
        id = next_order_id_++;
        Rest({.instrument = entry.instrument,
              .side = side,
              .price = quote.price,
              .id = id,
              .owner = {.participant = participant, .is_quote = true}},
             quote.qty);
        changed = true;
      }
    }
    if (changed) JournalQuote(participant, entry.instrument, side);
  }
  return PackStatus(bid.status, ask.status);
}

bool Matching::KeepsPriority(OrderId old_quote, Price price, Qty qty) const {
  if (old_quote == 0) return false;
  const Order& old = options_.order(options_.Find(old_quote));
  return old.price == price && qty <= old.qty;
}

std::uint32_t Matching::DeleteQuotes(ParticipantId participant) {
  std::uint32_t count = 0;
  for (std::size_t option = 1; option <= option_count_; ++option) {
    for (const Side side : kSides) {
      OrderId& id =
          QuoteOf(participant, static_cast<InstrumentId>(option), side);
      if (id == 0) continue;
      Delete(options_, id);
      id = 0;
      ++count;
    }
  }
  return count;
}

void Matching::DeleteEverything(ParticipantId participant) {
  for (OrderBook* book : {&future_, &options_}) {
    doomed_.clear();
    book->ForEachOrder([&](const Order& order) {
      if (OwnerOf(order.instrument, book->Find(order.id)).participant ==
          participant) {
        doomed_.push_back(order.id);
      }
    });
    for (const OrderId id : doomed_) Delete(*book, id);
  }
  for (std::size_t option = 1; option <= option_count_; ++option) {
    for (const Side side : kSides)
      QuoteOf(participant, static_cast<InstrumentId>(option), side) = 0;
  }
}

void Matching::MoveFuture(Price value) {
  constexpr std::int32_t kHalfTick = TickOf(Product::kFuture) / 2;
  const Price bid(value.units() - kHalfTick);
  const Price ask(value.units() + kHalfTick);
  SL_CHECK(IsValidPrice(kFutureId, bid));
  trades_.clear();
  for (FutureOrder& order : future_orders_) {
    if (order.id != 0) Delete(future_, order.id);
    order = {};
  }
  EnterFuture(Side::kBid, bid);
  EnterFuture(Side::kAsk, ask);
}

void Matching::EnterFuture(Side side, Price price) {
  const Incoming order{.instrument = kFutureId,
                       .side = side,
                       .price = price,
                       .id = next_order_id_++,
                       .owner = {.participant = kFutureMaker}};
  // Takes all orders that it crosses, so that the full size can rest.
  Qty unlimited = std::numeric_limits<Qty>::max();
  SL_CHECK(Match(order, unlimited));
  const bool rests = HasRoom(kFutureId, side, price);
  if (rests) Rest(order, kFutureQty);
  future_orders_[IndexOf(side)] = {.id = rests ? order.id : 0, .price = price};
}

void Matching::RestoreFuture() {
  for (const Side side : kSides) {
    const auto [id, price] = future_orders_[IndexOf(side)];
    if (id == 0) continue;
    const OrderBook::Slot slot = future_.Find(id);
    if (slot != OrderBook::kNoSlot) {
      if (future_.order(slot).qty == kFutureQty) continue;
      Delete(future_, id);
    }
    EnterFuture(side, price);
  }
}

void Matching::JournalQuote(ParticipantId participant, InstrumentId option,
                            Side side) {
  if (!quotes_are_journaled_[participant]) return;
  QuoteChange change{
      .participant = participant, .instrument = option, .side = side};
  if (const Order* const quote = FindQuote(participant, option, side)) {
    change.order_id = quote->id;
    change.price = quote->price;
    change.open_qty = quote->qty;
  }
  journal_.push_back(MakeRecord(0, Actor::kExchange, change));
}

const Order* Matching::FindQuote(ParticipantId participant, InstrumentId option,
                                 Side side) const {
  const OrderId id = quotes_[QuoteIndex(participant, option)][IndexOf(side)];
  return id == 0 ? nullptr : &options_.order(options_.Find(id));
}

std::size_t Matching::QuoteIndex(ParticipantId participant,
                                 InstrumentId option) const {
  SL_DCHECK(participant < participant_count_ && option >= 1 &&
            option <= option_count_);
  return participant * option_count_ + option - 1;
}

}  // namespace strikeline
