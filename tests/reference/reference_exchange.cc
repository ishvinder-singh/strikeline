#include "tests/reference/reference_exchange.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "base/time.h"
#include "base/types.h"
#include "exchange/exchange_config.h"
#include "protocol/feed_messages.h"
#include "protocol/order_messages.h"
#include "protocol/wire.h"
#include "tests/protocol/describe.h"

namespace strikeline {

ReferenceExchange::ReferenceExchange(ExchangeConfig config)
    : config_(std::move(config)) {}

void ReferenceExchange::LogOn(ParticipantId participant) {
  if (clients_.contains(participant)) Disconnect(participant);
  clients_[participant] = {};
}

void ReferenceExchange::Disconnect(ParticipantId participant) {
  clients_.erase(participant);
  std::erase_if(waiting_, [participant](const Waiting& waiting) {
    return waiting.participant == participant;
  });
  RemoveAllOf(participant, false);
  EndTransaction();
}

void ReferenceExchange::Restart() {
  ++epoch_;
  next_order_ = next_trade_ = (epoch_ - 1) * 1'099'511'627'776 + 1;
  orders_.clear();
  waiting_.clear();
  clients_.clear();
  accepted_.clear();
  last_order_ids_.clear();
  future_prices_.clear();
}

// Requests

ReferenceExchange::Limit ReferenceExchange::CheckLimit(
    TimeNs now, ParticipantId participant, std::uint32_t seq) {
  const std::uint32_t limit = config_.participants[participant].message_limit;
  std::vector<TimeNs>& accepted = accepted_[participant];
  const std::int64_t recent = std::ranges::count_if(accepted, [&](TimeNs time) {
    return now < time + config_.throttle_window;
  });
  if (limit == 0 || recent < limit) {
    accepted.push_back(now);
    if (clients_.contains(participant)) clients_[participant].rejects = 0;
    return Limit::kPassed;
  }
  if (!clients_.contains(participant)) return Limit::kRejected;
  Tell(participant,
       Reject{.request_seq = seq, .reason = RejectReason::kThrottled});
  if (++clients_[participant].rejects < config_.reject_limit)
    return Limit::kRejected;
  Disconnect(participant);
  return Limit::kDisconnected;
}

std::optional<RejectReason> ReferenceExchange::WhyNot(
    const std::vector<QuoteEntry>& entries, ParticipantId participant) const {
  const bool logs_on = config_.participants[participant].may_log_on;
  if (entries.empty() ||
      (logs_on && entries.size() > config_.max_quote_entries)) {
    return RejectReason::kMalformed;
  }
  std::set<InstrumentId> seen;
  for (const QuoteEntry& entry : entries) {
    if (entry.instrument < 1 || entry.instrument > config_.option_count)
      return RejectReason::kUnknownInstrument;
    if (entry.sides % 4 == 0) return RejectReason::kMalformed;
    if (!seen.insert(entry.instrument).second) return RejectReason::kMalformed;
  }
  if (!config_.participants[participant].may_quote)
    return RejectReason::kNotAllowed;
  if (clients_.contains(participant) && clients_.at(participant).blocked)
    return RejectReason::kQuotesBlocked;
  return std::nullopt;
}

bool ReferenceExchange::OnQuotes(TimeNs now, ParticipantId participant,
                                 std::uint32_t seq,
                                 const std::vector<QuoteEntry>& entries) {
  // The quotes of traders in the process are free.
  if (clients_.contains(participant)) {
    const Limit limit = CheckLimit(now, participant, seq);
    if (limit != Limit::kPassed) return limit == Limit::kRejected;
  }
  if (const auto reason = WhyNot(entries, participant)) {
    Tell(participant, Reject{.request_seq = seq, .reason = *reason});
    return true;
  }
  OrderId first_id = 0;
  std::string statuses;
  for (const QuoteEntry& entry : entries) {
    struct Wanted {
      Side side;
      bool selected;
      std::int32_t price;
      Qty qty;
    };
    const std::array<Wanted, 2> wanted = {
        {{Side::kBid, entry.sides % 2 == 1, entry.bid_price.units(),
          entry.bid_qty},
         {Side::kAsk, entry.sides / 2 % 2 == 1, entry.ask_price.units(),
          entry.ask_qty}}};
    const bool two_new_sides = wanted[0].selected && wanted[1].selected &&
                               wanted[0].qty != 0 && wanted[1].qty != 0;
    const bool pair_is_bad =
        two_new_sides && wanted[0].price >= wanted[1].price;

    const auto is_good = [&](const Wanted& w) {
      return !pair_is_bad && IsGood(entry.instrument, w.price, w.qty);
    };
    const auto stays = [&](const Wanted& w) {
      const auto old = QuoteOf(participant, entry.instrument, w.side);
      return is_good(w) && old && old->price == w.price && w.qty <= old->qty;
    };
    for (const Wanted& w : wanted) {
      const auto old = QuoteOf(participant, entry.instrument, w.side);
      if (w.selected && old && !stays(w)) Remove(*old);
    }
    int status = 0;
    for (const Wanted& w : wanted) {
      int code = 0;
      if (!w.selected) {
        code = 0;
      } else if (w.qty == 0) {
        code = 3;
      } else if (!is_good(w)) {
        code = 5;
      } else if (const auto old =
                     QuoteOf(participant, entry.instrument, w.side);
                 old && stays(w)) {
        code = 2;
        if (w.qty < old->qty) {
          SetQty(*old, w.qty);
          Publish(entry.instrument, OrderReduce{.side = w.side,
                                                .instrument = entry.instrument,
                                                .order_id = old->id,
                                                .new_qty = w.qty});
        }
      } else if (Crosses(entry.instrument, w.side, w.price)) {
        code = 4;
      } else if (!HasRoom(entry.instrument, w.side, w.price)) {
        code = 6;
      } else {
        code = 1;
        if (first_id == 0) first_id = next_order_;
        Rest({.id = next_order_++,
              .instrument = entry.instrument,
              .side = w.side,
              .price = w.price,
              .qty = w.qty,
              .participant = participant,
              .is_quote = true,
              .client_order_id = 0});
      }
      status += w.side == Side::kBid ? code : 16 * code;
    }
    statuses += (statuses.empty() ? "" : ",") + std::to_string(status);
  }
  if (clients_.contains(participant)) {
    messages_[participant].push_back(
        "MassQuoteAck first_order_id=" + std::to_string(first_id) +
        " request_seq=" + std::to_string(seq) + " entry_count=" +
        std::to_string(entries.size()) + " status=" + statuses);
  }
  EndTransaction();
  return true;
}

std::optional<RejectReason> ReferenceExchange::WhyNot(
    const NewOrder& order, ParticipantId participant) const {
  if (static_cast<int>(order.side) > 1 || static_cast<int>(order.tif) > 1)
    return RejectReason::kMalformed;
  if (order.instrument > config_.option_count)
    return RejectReason::kUnknownInstrument;
  if (!IsGood(order.instrument, order.price.units(), 1))
    return RejectReason::kBadPrice;
  if (!IsGood(order.instrument, order.price.units(), order.qty))
    return RejectReason::kBadQuantity;
  const auto last = last_order_ids_.find(participant);
  const ClientOrderId last_id =
      last == last_order_ids_.end() ? 0 : last->second;
  if (config_.participants[participant].may_log_on &&
      order.client_order_id <= last_id) {
    return RejectReason::kClientOrderIdNotAscending;
  }
  return std::nullopt;
}

bool ReferenceExchange::OnOrder(TimeNs now, ParticipantId participant,
                                std::uint32_t seq, const NewOrder& order) {
  const Limit limit = CheckLimit(now, participant, seq);
  if (limit != Limit::kPassed) return limit == Limit::kRejected;
  auto reason = WhyNot(order, participant);
  const bool waits = !reason && config_.deferral > 0 &&
                     order.instrument != kFutureId &&
                     Crosses(order.instrument, order.side, order.price.units());
  if (waits && waiting_.size() == config_.max_deferred_orders)
    reason = RejectReason::kCapacity;
  if (reason) {
    Tell(participant, Reject{.request_seq = seq, .reason = *reason});
  } else if (waits) {
    last_order_ids_[participant] = order.client_order_id;
    waiting_.push_back({now + config_.deferral, participant, seq, order});
    Tell(participant, OrderAck{.client_order_id = order.client_order_id,
                               .request_seq = seq,
                               .status = OrderStatus::kDeferred});
  } else {
    EnterOrder(now, participant, seq, order);
  }
  return true;
}

void ReferenceExchange::ReleaseDeferred(TimeNs now) {
  while (!waiting_.empty() && waiting_.front().release <= now)
    ReleaseFirst(waiting_.front().release);
}

void ReferenceExchange::ReleaseFirst(TimeNs now) {
  const Waiting next = waiting_.at(0);
  waiting_.erase(waiting_.begin());
  EnterOrder(now, next.participant, next.seq, next.order);
}

void ReferenceExchange::EnterOrder(TimeNs now, ParticipantId participant,
                                   std::uint32_t seq, const NewOrder& order) {
  const bool may_rest = order.tif == TimeInForce::kDay;
  if (may_rest && !HasRoom(order.instrument, order.side, order.price.units())) {
    Tell(participant,
         Reject{.request_seq = seq, .reason = RejectReason::kCapacity});
    return;
  }
  ClientOrderId& last_id = last_order_ids_[participant];
  last_id = std::max(last_id, order.client_order_id);
  Resting incoming{.id = next_order_++,
                   .instrument = order.instrument,
                   .side = order.side,
                   .price = order.price.units(),
                   .qty = order.qty,
                   .participant = participant,
                   .is_quote = false,
                   .client_order_id = order.client_order_id};
  Tell(participant, OrderAck{.client_order_id = order.client_order_id,
                             .order_id = incoming.id,
                             .request_seq = seq});
  bool stopped = false;
  incoming.qty = Trade(now, incoming, stopped);
  if (incoming.qty > 0 && may_rest && !stopped) {
    Rest(incoming);
  } else if (incoming.qty > 0) {
    Tell(participant,
         OrderDone{.client_order_id = order.client_order_id,
                   .unfilled_qty = incoming.qty,
                   .reason = stopped ? DoneReason::kSelfTrade
                                     : DoneReason::kImmediateOrCancel});
  }
  if (order.instrument == kFutureId) RestoreFuture(now);
  EndTransaction();
  ActOnProtection();
}

Qty ReferenceExchange::Trade(TimeNs now, const Resting& incoming,
                             bool& stopped) {
  Qty left = incoming.qty;
  while (left > 0) {
    const auto found =
        Best(incoming.instrument,
             incoming.side == Side::kBid ? Side::kAsk : Side::kBid);
    if (!found || !Crosses(incoming.instrument, incoming.side, incoming.price))
      break;
    const Resting best = *found;
    if (best.participant == incoming.participant) {
      stopped = true;
      return left;
    }
    const Qty qty = left < best.qty ? left : best.qty;
    left -= qty;
    const TradeId trade = next_trade_++;
    ReportFill(now, incoming, trade, best.price, qty, left);
    ReportFill(now, best, trade, best.price, qty, best.qty - qty);
    Publish(best.instrument, OrderExecute{.side = best.side,
                                          .instrument = best.instrument,
                                          .order_id = best.id,
                                          .trade_id = trade,
                                          .price = Price(best.price),
                                          .qty = qty});
    SetQty(best, best.qty - qty);
  }
  return left;
}

void ReferenceExchange::ReportFill(TimeNs now, const Resting& order,
                                   TradeId trade, std::int32_t price, Qty qty,
                                   Qty leaves) {
  if (!clients_.contains(order.participant)) return;
  Tell(order.participant,
       Fill{.order_id = order.id,
            .client_order_id = order.client_order_id,
            .trade_id = trade,
            .price = Price(price),
            .qty = qty,
            .leaves_qty = leaves,
            .instrument = order.instrument,
            .side = order.side,
            .is_quote = static_cast<std::uint8_t>(order.is_quote ? 1 : 0)});
  Client& client = clients_[order.participant];
  if (!order.is_quote || client.window == 0 || client.limit == 0) return;
  client.quote_trades.push_back({now, qty});
  std::int64_t volume = 0;
  for (const Client::QuoteTrade& past : client.quote_trades) {
    if (static_cast<std::uint64_t>(now - past.time) < client.window)
      volume += past.qty;
  }
  if (volume > client.limit) client.over_limit = true;
}

void ReferenceExchange::ActOnProtection() {
  for (auto& [participant, client] : clients_) {
    if (!client.over_limit) continue;
    client.over_limit = false;
    client.blocked = true;
    client.quote_trades.clear();
    const auto quotes = std::ranges::count_if(
        Book(Product::kOptions), [id = participant](const Resting& order) {
          return order.participant == id && order.is_quote;
        });
    Tell(participant,
         QuotesDeleted{.count = static_cast<std::uint32_t>(quotes)});
    RemoveAllOf(participant, true);
    EndTransaction();
  }
}

bool ReferenceExchange::OnDeleteAll(TimeNs now, ParticipantId participant,
                                    std::uint32_t seq,
                                    const DeleteAllQuotes& request) {
  const Limit limit = CheckLimit(now, participant, seq);
  if (limit != Limit::kPassed) return limit == Limit::kRejected;
  if (request.product != Product::kOptions) {
    Tell(participant,
         Reject{.request_seq = seq, .reason = RejectReason::kNotAllowed});
    return true;
  }
  const std::size_t before = CountOrders(Product::kOptions);
  RemoveAllOf(participant, true);
  Tell(participant, Ack{.request_seq = seq,
                        .count = static_cast<std::uint32_t>(
                            before - CountOrders(Product::kOptions))});
  EndTransaction();
  return true;
}

bool ReferenceExchange::OnSetProtection(TimeNs now, ParticipantId participant,
                                        std::uint32_t seq,
                                        const SetProtection& request) {
  const Limit limit = CheckLimit(now, participant, seq);
  if (limit != Limit::kPassed) return limit == Limit::kRejected;
  if (request.product != Product::kOptions) {
    Tell(participant,
         Reject{.request_seq = seq, .reason = RejectReason::kNotAllowed});
  } else if (request.volume_limit < 0) {
    Tell(participant,
         Reject{.request_seq = seq, .reason = RejectReason::kBadQuantity});
  } else {
    Client& client = clients_[participant];
    client.window = request.window_ns;
    client.limit = request.volume_limit;
    client.quote_trades.clear();
    Tell(participant, Ack{.request_seq = seq});
  }
  return true;
}

bool ReferenceExchange::OnReactivate(TimeNs now, ParticipantId participant,
                                     std::uint32_t seq,
                                     const ReactivateQuotes& request) {
  const Limit limit = CheckLimit(now, participant, seq);
  if (limit != Limit::kPassed) return limit == Limit::kRejected;
  if (request.product != Product::kOptions) {
    Tell(participant,
         Reject{.request_seq = seq, .reason = RejectReason::kNotAllowed});
  } else {
    clients_[participant].blocked = false;
    Tell(participant, Ack{.request_seq = seq});
  }
  return true;
}

// The future

void ReferenceExchange::MoveFuture(TimeNs now, std::int32_t value) {
  RemoveAllOf(kFutureMaker, false);
  future_prices_.clear();
  EnterFutureSide(now, Side::kBid, value - 25);
  EnterFutureSide(now, Side::kAsk, value + 25);
  EndTransaction();
  ActOnProtection();
}

void ReferenceExchange::EnterFutureSide(TimeNs now, Side side,
                                        std::int32_t price) {
  Resting order{.id = next_order_++,
                .instrument = kFutureId,
                .side = side,
                .price = price,
                .qty = 1'000'000'000,
                .participant = kFutureMaker,
                .is_quote = false,
                .client_order_id = 0};
  bool stopped = false;
  Trade(now, order, stopped);
  order.qty = 100;
  future_prices_.erase(side);
  if (!HasRoom(kFutureId, side, price)) return;
  Rest(order);
  future_prices_[side] = price;
}

void ReferenceExchange::RestoreFuture(TimeNs now) {
  for (const Side side : {Side::kBid, Side::kAsk}) {
    if (!future_prices_.contains(side)) continue;
    const auto order = QuoteOf(kFutureMaker, kFutureId, side);
    if (order && order->qty == 100) continue;
    if (order) Remove(*order);
    EnterFutureSide(now, side, future_prices_.at(side));
  }
}

// The list of orders

void ReferenceExchange::Rest(const Resting& order) {
  orders_[order.instrument].push_back(order);
  Publish(order.instrument, OrderAdd{.side = order.side,
                                     .instrument = order.instrument,
                                     .order_id = order.id,
                                     .price = Price(order.price),
                                     .qty = order.qty});
}

void ReferenceExchange::Remove(const Resting& order) {
  Publish(order.instrument, OrderDelete{.side = order.side,
                                        .instrument = order.instrument,
                                        .order_id = order.id});
  SetQty(order, 0);
}

void ReferenceExchange::SetQty(const Resting& order, Qty qty) {
  std::vector<Resting>& list = orders_.at(order.instrument);
  const auto place = std::ranges::find(list, order.id, &Resting::id);
  if (qty == 0) {
    list.erase(place);
  } else {
    place->qty = qty;
  }
}

void ReferenceExchange::RemoveAllOf(ParticipantId participant,
                                    bool quotes_only) {
  for (const Product product : {Product::kFuture, Product::kOptions}) {
    for (const Resting& order : Book(product)) {
      if (order.participant == participant && (order.is_quote || !quotes_only))
        Remove(order);
    }
  }
}

std::vector<ReferenceExchange::Resting> ReferenceExchange::Book(
    Product product) const {
  std::vector<Resting> book;
  for (const auto& [instrument, list] : orders_) {
    if ((instrument == kFutureId) == (product == Product::kFuture))
      book.insert(book.end(), list.begin(), list.end());
  }
  // Orders at the same price keep the sequence of the list.
  std::ranges::stable_sort(book, [](const Resting& a, const Resting& b) {
    if (a.instrument != b.instrument) return a.instrument < b.instrument;
    if (a.side != b.side) return a.side == Side::kBid;
    return a.side == Side::kBid ? a.price > b.price : a.price < b.price;
  });
  return book;
}

std::size_t ReferenceExchange::CountOrders(Product product) const {
  std::size_t count = 0;
  for (const auto& [instrument, list] : orders_) {
    if ((instrument == kFutureId) == (product == Product::kFuture))
      count += list.size();
  }
  return count;
}

std::optional<ReferenceExchange::Resting> ReferenceExchange::Best(
    InstrumentId instrument, Side side) const {
  std::optional<Resting> best;
  const auto found = orders_.find(instrument);
  if (found == orders_.end()) return best;
  for (const Resting& order : found->second) {
    if (order.side != side) continue;
    if (!best || (side == Side::kBid ? order.price > best->price
                                     : order.price < best->price)) {
      best = order;
    }
  }
  return best;
}

std::optional<ReferenceExchange::Resting> ReferenceExchange::QuoteOf(
    ParticipantId participant, InstrumentId instrument, Side side) const {
  const auto found = orders_.find(instrument);
  if (found == orders_.end()) return std::nullopt;
  for (const Resting& order : found->second) {
    if (order.participant == participant && order.side == side &&
        (order.is_quote || participant == kFutureMaker)) {
      return order;
    }
  }
  return std::nullopt;
}

bool ReferenceExchange::Crosses(InstrumentId instrument, Side side,
                                std::int32_t price) const {
  if (side == Side::kBid) {
    const auto ask = Best(instrument, Side::kAsk);
    return ask && price >= ask->price;
  }
  const auto bid = Best(instrument, Side::kBid);
  return bid && price <= bid->price;
}

bool ReferenceExchange::HasRoom(InstrumentId instrument, Side side,
                                std::int32_t price) const {
  const Product product = ProductOf(instrument);
  if (CountOrders(product) >= config_.max_resting_orders) return false;
  std::set<std::int32_t> prices = {price};
  if (const auto found = orders_.find(instrument); found != orders_.end()) {
    for (const Resting& order : found->second)
      if (order.side == side) prices.insert(order.price);
  }
  return prices.size() <= 64;
}

bool ReferenceExchange::IsGood(InstrumentId instrument, std::int32_t price,
                               Qty qty) {
  const std::int32_t tick = instrument == kFutureId ? 50 : 10;
  return price > 0 && price % tick == 0 && qty >= 1 && qty <= 10'000;
}

// Results

template <class Message>
void ReferenceExchange::Tell(ParticipantId participant, Message message) {
  if (!clients_.contains(participant)) return;
  message.header = HeaderFor<Message>(0, 0);
  messages_[participant].push_back(DescribeMessage(AsBytes(message)));
}

template <class Message>
void ReferenceExchange::Publish(InstrumentId instrument,
                                const Message& message) {
  open_transactions_[instrument == kFutureId ? Product::kFuture
                                             : Product::kOptions]
      .push_back(Describe(message));
}

void ReferenceExchange::EndTransaction() {
  for (auto& [product, lines] : open_transactions_) {
    if (!lines.empty())
      transactions_[product].push_back(std::exchange(lines, {}));
  }
}

std::vector<std::string> ReferenceExchange::TakeMessages(
    ParticipantId participant) {
  return std::exchange(messages_[participant], {});
}

std::vector<std::vector<std::string>> ReferenceExchange::TakeTransactions(
    Product channel) {
  return std::exchange(transactions_[channel], {});
}

}  // namespace strikeline
