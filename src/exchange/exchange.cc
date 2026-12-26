#include "exchange/exchange.h"

#include <algorithm>
#include <array>
#include <bitset>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <utility>

#include "base/check.h"
#include "base/time.h"
#include "base/types.h"
#include "exchange/exchange_config.h"
#include "exchange/exchange_sink.h"
#include "exchange/matching.h"
#include "journal/records.h"
#include "protocol/order_messages.h"
#include "protocol/wire.h"

namespace strikeline {
namespace {

constexpr TimeNs kHeartbeatAfter = kSecond;
constexpr TimeNs kSilenceLimit = 3 * kSecond;

std::uint64_t ToWire(TimeNs time) { return static_cast<std::uint64_t>(time); }

}  // namespace

Exchange::Participant::Participant(const ParticipantConfig& configuration,
                                   const ExchangeConfig& exchange)
    : config(configuration),
      window(configuration.message_limit, exchange.throttle_window) {
  if (config.may_log_on) kept.fills.reserve(exchange.max_fills);
}

Exchange::Exchange(const ExchangeConfig& config, TimeNs now)
    : config_(config),
      future_feed_(Product::kFuture, config.heartbeat_interval,
                   config.snapshot_interval_future),
      options_feed_(Product::kOptions, config.heartbeat_interval,
                    config.snapshot_interval_options),
      matching_(config, future_feed_, options_feed_, records_),
      deferred_(config.max_deferred_orders) {
  SL_CHECK(!config.participants.empty() &&
           config.participants.size() <= kMaxParticipants);
  SL_CHECK(!config.participants[kFutureMaker].may_log_on);
  SL_CHECK(config.max_quote_entries >= 1 &&
           config.max_quote_entries <= kMaxQuoteEntries);
  participants_.reserve(config.participants.size());
  for (const ParticipantConfig& participant : config.participants)
    participants_.emplace_back(participant, config);
  connections_.reserve(kMaxConnections);
  for (std::size_t i = 0; i < kMaxConnections; ++i)
    connections_.emplace_back(config.max_unsent_bytes);
  // One order can trade with every resting order.
  records_.reserve(2 * config.max_resting_orders + 2 * kMaxQuoteEntries +
                   kMaxConnections);
  StartEpoch(now);
}

void Exchange::StartEpoch(TimeNs now) {
  records_.push_back(
      MakeRecord(now, Actor::kExchange, EpochStarted{.epoch = epoch_}));
  matching_.Restart(epoch_);
  future_feed_.Restart(now, epoch_);
  options_feed_.Restart(now, epoch_);
}

void Exchange::Resume(TimeNs now, std::uint16_t epoch,
                      ParticipantId participant, KeptState kept) {
  SL_CHECK(kept.fills.size() <= config_.max_fills);
  epoch_ = epoch;
  records_.clear();
  // Appending a fill must not allocate memory.
  kept.fills.reserve(config_.max_fills);
  Participant& p = participants_.at(participant);
  p.kept = std::move(kept);
  ResetProtectionCount(p);
  StartEpoch(now);
}

// Connections

void Exchange::OnConnected(TimeNs now, ConnectionId connection) {
  Connection& c = connections_.at(connection);
  SL_CHECK(!c.open);
  c.open = true;
  c.participant = kNobody;
  c.decoder.Reset();
  c.next_seq = 1;
  c.last_received = c.last_sent = now;
  c.output.Clear();
  c.overflowed = false;
}

void Exchange::OnBytes(TimeNs now, ConnectionId connection,
                       std::span<const std::byte> bytes, ExchangeSink& sink) {
  Connection& c = connections_[connection];
  if (!c.open) return;
  // Before the logon, bytes do not buy more time. Otherwise strangers could
  // keep all connections busy.
  if (c.participant != kNobody) c.last_received = now;
  const bool intact =
      c.decoder.Feed(bytes, [&](std::span<const std::byte> message) {
        OnMessage(now, connection, message, sink);
        return c.open;
      });
  if (!intact && c.open) Close(now, connection, sink);
}

void Exchange::OnWritable(ConnectionId connection, ExchangeSink& sink) {
  if (connections_[connection].open) Flush(connection, sink);
}

void Exchange::OnDisconnected(TimeNs now, ConnectionId connection,
                              ExchangeSink& sink) {
  if (connections_[connection].open) EndConnection(now, connection, sink);
}

void Exchange::OnMessage(TimeNs now, ConnectionId connection,
                         std::span<const std::byte> message,
                         ExchangeSink& sink) {
  Connection& c = connections_[connection];
  const auto header = Load<MessageHeader>(message);
  if (c.participant != kNobody) SetRequest(now, c.participant, header);
  if (header.seq != c.next_seq) {
    RejectAndClose(now, connection, header.seq, RejectReason::kSequence, sink);
    return;
  }
  ++c.next_seq;
  if (header.type == MessageType::kLogon) {
    LogOn(now, connection, message, sink);
    return;
  }
  if (c.participant == kNobody) {
    RejectAndClose(now, connection, header.seq, RejectReason::kNotLoggedOn,
                   sink);
    return;
  }

  const ParticipantId id = c.participant;
  Participant& participant = participants_[id];
  const bool fits = LengthFitsType(message);
  const bool is_free = header.type == MessageType::kHeartbeat && fits;
  const bool accepted = is_free || participant.window.Accept(now);
  SetRequest(now, id, header);
  if (!accepted) {
    if (++participant.rejects_in_a_row == config_.reject_limit) {
      RejectAndClose(now, connection, header.seq, RejectReason::kThrottled,
                     sink);
    } else {
      RespondReject(now, id, header.seq, RejectReason::kThrottled);
      Finish(now, sink);
    }
    return;
  }
  if (!is_free) participant.rejects_in_a_row = 0;
  if (fits) {
    OnRequest(now, id, message);
  } else {
    RespondReject(now, id, header.seq, RejectReason::kMalformed);
  }
  Finish(now, sink);
}

void Exchange::LogOn(TimeNs now, ConnectionId connection,
                     std::span<const std::byte> message, ExchangeSink& sink) {
  Connection& c = connections_[connection];
  const bool fits = LengthFitsType(message);
  const Logon logon = fits ? Load<Logon>(message) : Logon{};
  if (c.participant != kNobody || !fits || logon.version != kProtocolVersion ||
      logon.participant >= participants_.size() ||
      !participants_[logon.participant].config.may_log_on ||
      logon.last_fill_seq > participants_[logon.participant].kept.last_seq) {
    RejectAndClose(now, connection, Load<MessageHeader>(message).seq,
                   RejectReason::kNotAllowed, sink);
    return;
  }

  Participant& participant = participants_[logon.participant];
  if (participant.connection != kNobody)
    Close(now, participant.connection, sink);
  participant.connection = connection;
  c.participant = logon.participant;
  const auto first_missed = std::upper_bound(
      participant.kept.fills.begin(), participant.kept.fills.end(),
      logon.last_fill_seq, [](std::uint32_t seq, const Fill& fill) {
        return seq < fill.header.seq;
      });
  const std::span<const Fill> missed(first_missed,
                                     participant.kept.fills.end());
  c.output.Start(
      LogonAck{.header = HeaderFor<LogonAck>(++participant.kept.last_seq,
                                             ToWire(now)),
               .throttle_window_ns = ToWire(config_.throttle_window),
               .throttle_limit = participant.config.message_limit,
               .reject_limit = config_.reject_limit,
               .epoch = epoch_,
               .max_quote_entries = config_.max_quote_entries,
               .session_id = ++participant.kept.session_id,
               .resent_fills = static_cast<std::uint32_t>(missed.size()),
               .window_used = participant.window.Used(now)},
      missed);
  c.last_received = c.last_sent = now;
  records_.push_back(MakeRecord(
      now, Actor::kExchange,
      ConnectionChange{.participant = logon.participant, .is_open = 1}));
  Flush(connection, sink);
  Publish(now, sink);
}

// Requests

void Exchange::SetRequest(TimeNs now, ParticipantId participant,
                          const MessageHeader& header) {
  request_ = {.participant = participant,
              .seq = header.seq,
              .window_used = participants_[participant].window.Used(now),
              .message_type = static_cast<std::uint8_t>(header.type)};
}

void Exchange::OnRequest(TimeNs now, ParticipantId participant,
                         std::span<const std::byte> message) {
  const auto header = Load<MessageHeader>(message);
  // Only options have quotes.
  const auto accept_product = [&](Product product) {
    if (product == Product::kOptions) return true;
    RespondReject(now, participant, header.seq, RejectReason::kNotAllowed);
    return false;
  };
  switch (header.type) {
    case MessageType::kMassQuote:
      OnMassQuote(now, participant, message);
      break;
    case MessageType::kDeleteAllQuotes:
      if (accept_product(Load<DeleteAllQuotes>(message).product)) {
        Respond(now, participant,
                Ack{.request_seq = header.seq,
                    .count = matching_.DeleteQuotes(participant)});
      }
      break;
    case MessageType::kNewOrder:
      OnNewOrder(now, participant, header.seq, Load<NewOrder>(message));
      break;
    case MessageType::kSetProtection: {
      const auto request = Load<SetProtection>(message);
      if (accept_product(request.product))
        OnSetProtection(now, participant, request);
      break;
    }
    case MessageType::kReactivateQuotes:
      if (accept_product(Load<ReactivateQuotes>(message).product)) {
        participants_[participant].quotes_blocked = false;
        Respond(now, participant, Ack{.request_seq = header.seq});
      }
      break;
    default:  // a heartbeat
      break;
  }
}

void Exchange::OnMassQuote(TimeNs now, ParticipantId participant,
                           std::span<const std::byte> message) {
  const auto request = Load<MassQuote>(message);
  const std::size_t count = request.entry_count;
  const auto reject = [&](RejectReason reason) {
    RespondReject(now, participant, request.header.seq, reason);
  };
  if (count == 0 || count > config_.max_quote_entries)
    return reject(RejectReason::kMalformed);
  if (request.product != Product::kOptions)
    return reject(RejectReason::kNotAllowed);
  std::array<QuoteEntry, kMaxQuoteEntries> buffer;
  std::memcpy(buffer.data(), message.data() + sizeof(MassQuote),
              count * sizeof(QuoteEntry));
  const auto entries = std::span<const QuoteEntry>(buffer).first(count);
  if (const auto reason = CheckEntries(entries)) return reject(*reason);
  if (!participants_[participant].config.may_quote)
    return reject(RejectReason::kNotAllowed);
  if (participants_[participant].quotes_blocked)
    return reject(RejectReason::kQuotesBlocked);

  const OrderId first_id = matching_.next_order_id();
  std::array<std::byte, MassQuoteAckLength(kMaxQuoteEntries)> response{};
  std::uint16_t rejected_sides = 0;
  for (std::size_t i = 0; i < count; ++i) {
    const std::uint8_t status = matching_.EnterQuote(participant, entries[i]);
    response[sizeof(MassQuoteAck) + i] = std::byte{status};
    for (const Side side : kSides) {
      if (StatusOf(side, status) >= QuoteStatus::kWouldCross) ++rejected_sides;
    }
  }
  if (request_) request_->rejected_sides = rejected_sides;
  const bool any_new = matching_.next_order_id() != first_id;
  const std::size_t length = MassQuoteAckLength(count);
  const MassQuoteAck ack{
      .header = HeaderFor<MassQuoteAck>(
          ++participants_[participant].kept.last_seq, ToWire(now), length),
      .first_order_id = any_new ? first_id : 0,
      .request_seq = request.header.seq,
      .entry_count = request.entry_count};
  std::memcpy(response.data(), &ack, sizeof(ack));
  AddOutput(now, connections_[participants_[participant].connection],
            std::span(response).first(length));
}

std::optional<RejectReason> Exchange::CheckEntries(
    std::span<const QuoteEntry> entries) const {
  std::bitset<kMaxOptions + 1> seen;
  for (const QuoteEntry& entry : entries) {
    if (entry.instrument == kFutureId || !matching_.IsKnown(entry.instrument))
      return RejectReason::kUnknownInstrument;
    if ((entry.sides & (QuoteEntry::kBidBit | QuoteEntry::kAskBit)) == 0 ||
        seen[entry.instrument]) {
      return RejectReason::kMalformed;
    }
    seen[entry.instrument] = true;
  }
  return std::nullopt;
}

void Exchange::OnNewOrder(TimeNs now, ParticipantId participant,
                          std::uint32_t request_seq, const NewOrder& order) {
  if (const auto reason = CheckOrder(participant, order))
    return RespondReject(now, participant, request_seq, *reason);
  if (config_.deferral == 0 || order.instrument == kFutureId ||
      !matching_.CouldTrade(order.instrument, order.side, order.price)) {
    return EnterOrder(now, participant, request_seq, order);
  }
  if (deferred_.full()) {
    return RespondReject(now, participant, request_seq,
                         RejectReason::kCapacity);
  }
  participants_[participant].last_client_order_id = order.client_order_id;
  deferred_.push_back({.release = now + config_.deferral,
                       .participant = participant,
                       .request_seq = request_seq,
                       .order = order});
  Respond(now, participant,
          OrderAck{.client_order_id = order.client_order_id,
                   .request_seq = request_seq,
                   .status = OrderStatus::kDeferred});
}

std::optional<RejectReason> Exchange::CheckOrder(ParticipantId participant,
                                                 const NewOrder& order) const {
  if (order.side > Side::kAsk || order.tif > TimeInForce::kImmediateOrCancel)
    return RejectReason::kMalformed;
  if (!matching_.IsKnown(order.instrument))
    return RejectReason::kUnknownInstrument;
  if (!IsValidPrice(order.instrument, order.price))
    return RejectReason::kBadPrice;
  if (!IsValidQty(order.qty)) return RejectReason::kBadQuantity;
  // The number protects clients that log on; traders in this process need none.
  const Participant& p = participants_[participant];
  if (p.config.may_log_on && order.client_order_id <= p.last_client_order_id)
    return RejectReason::kClientOrderIdNotAscending;
  return std::nullopt;
}

void Exchange::EnterOrder(TimeNs now, ParticipantId participant,
                          std::uint32_t request_seq, const NewOrder& order) {
  // Decided before the order trades, because it could not be rejected later.
  if (order.tif == TimeInForce::kDay &&
      !matching_.HasRoom(order.instrument, order.side, order.price)) {
    return RespondReject(now, participant, request_seq,
                         RejectReason::kCapacity);
  }
  // While a deferred order waited, orders with higher numbers may have entered.
  ClientOrderId& last_id = participants_[participant].last_client_order_id;
  last_id = std::max(last_id, order.client_order_id);
  const auto result = matching_.EnterOrder(participant, order);
  Respond(now, participant,
          OrderAck{.client_order_id = order.client_order_id,
                   .order_id = result.order_id,
                   .request_seq = request_seq});
  ReportTrades(now);
  if (result.done) {
    Respond(now, participant,
            OrderDone{.client_order_id = order.client_order_id,
                      .unfilled_qty = result.unfilled_qty,
                      .reason = *result.done});
  }
}

void Exchange::ReleaseDeferred(TimeNs now, ExchangeSink& sink) {
  const DeferredOrder deferred = deferred_.front();
  deferred_.pop_front();
  EnterOrder(now, deferred.participant, deferred.request_seq, deferred.order);
  Finish(now, sink);
}

void Exchange::OnSetProtection(TimeNs now, ParticipantId participant,
                               const SetProtection& request) {
  if (request.volume_limit < 0) {
    return RespondReject(now, participant, request.header.seq,
                         RejectReason::kBadQuantity);
  }
  Participant& p = participants_[participant];
  const bool on = request.window_ns > 0 && request.volume_limit > 0;
  p.protection_window = on ? request.window_ns : 0;
  p.protection_limit = request.volume_limit;
  ResetProtectionCount(p);
  Respond(now, participant, Ack{.request_seq = request.header.seq});
}

// Traders in this process

void Exchange::OnOrder(TimeNs now, ParticipantId participant,
                       const NewOrder& order, ExchangeSink& sink) {
  Participant& p = participants_.at(participant);
  SL_CHECK(!p.config.may_log_on);
  const bool accepted = p.window.Accept(now);
  SetRequest(now, participant, {.type = MessageType::kNewOrder});
  if (accepted) {
    OnNewOrder(now, participant, 0, order);
  } else {
    RespondReject(now, participant, 0, RejectReason::kThrottled);
  }
  Finish(now, sink);
}

void Exchange::OnQuotes(TimeNs now, ParticipantId participant,
                        std::span<const QuoteEntry> entries,
                        ExchangeSink& sink) {
  const ParticipantConfig& config = participants_.at(participant).config;
  SL_CHECK(!config.may_log_on && config.may_quote);
  SL_CHECK(!CheckEntries(entries));
  for (const QuoteEntry& entry : entries)
    matching_.EnterQuote(participant, entry);
  Finish(now, sink);
}

void Exchange::OnFutureMove(TimeNs now, Price value, ExchangeSink& sink) {
  matching_.MoveFuture(value);
  ReportTrades(now);
  Finish(now, sink);
}

// Responses

void Exchange::ReportTrades(TimeNs now) {
  for (const Trade& trade : matching_.trades()) {
    ReportFill(now, trade, trade.incoming);
    ReportFill(now, trade, trade.resting);
  }
}

void Exchange::ReportFill(TimeNs now, const Trade& trade,
                          const TradeParty& party) {
  Participant& p = participants_[party.participant];
  if (!p.config.may_log_on) return;
  // Without its fill, a client could no longer find out its position.
  SL_CHECK(p.kept.fills.size() < config_.max_fills);
  p.kept.fills.push_back(
      {.header = HeaderFor<Fill>(++p.kept.last_seq, ToWire(now)),
       .order_id = party.order_id,
       .client_order_id = party.client_order_id,
       .trade_id = trade.id,
       .price = trade.price,
       .qty = trade.qty,
       .leaves_qty = party.leaves_qty,
       .instrument = trade.instrument,
       .side = party.side,
       .is_quote = party.is_quote ? std::uint8_t{1} : std::uint8_t{0}});
  AddOutput(now, connections_[p.connection], AsBytes(p.kept.fills.back()));
  if (party.is_quote) CountForProtection(p, p.kept.fills.back());
}

void Exchange::CountForProtection(Participant& participant, const Fill& fill) {
  if (participant.protection_window == 0) return;
  participant.counted_qty += fill.qty;
  // The window ends at this fill. A fill at time t counts until just before
  // t + window.
  const std::uint64_t now = fill.header.send_time_ns;
  for (;; ++participant.first_counted) {
    const Fill& oldest = participant.kept.fills[participant.first_counted];
    if (now - oldest.header.send_time_ns < participant.protection_window) break;
    if (oldest.is_quote != 0) participant.counted_qty -= oldest.qty;
  }
  if (participant.counted_qty > participant.protection_limit)
    participant.protection_due = true;
}

void Exchange::ResetProtectionCount(Participant& participant) {
  participant.first_counted = participant.kept.fills.size();
  participant.counted_qty = 0;
  participant.protection_due = false;
}

template <class Message>
void Exchange::Respond(TimeNs now, ParticipantId participant, Message message) {
  Participant& p = participants_[participant];
  if (p.connection == kNobody) return;
  message.header = HeaderFor<Message>(++p.kept.last_seq, ToWire(now));
  AddOutput(now, connections_[p.connection], AsBytes(message));
}

void Exchange::RespondReject(TimeNs now, ParticipantId participant,
                             std::uint32_t request_seq, RejectReason reason) {
  // There is none at the release of a deferred order.
  if (request_) request_->reject_reason = static_cast<std::uint8_t>(reason);
  Respond(now, participant,
          Reject{.request_seq = request_seq, .reason = reason});
}

void Exchange::AddOutput(TimeNs now, Connection& connection,
                         std::span<const std::byte> bytes) {
  connection.last_sent = now;
  if (!connection.overflowed)
    connection.overflowed = !connection.output.Add(bytes);
}

// The end of a request and of a connection

void Exchange::Finish(TimeNs now, ExchangeSink& sink) {
  for (ConnectionId i = 0; i < connections_.size(); ++i)
    if (connections_[i].open) Flush(i, sink);
  Publish(now, sink);

  for (ParticipantId i = 0; i < participants_.size(); ++i) {
    Participant& participant = participants_[i];
    if (!participant.protection_due) continue;
    ResetProtectionCount(participant);
    participant.quotes_blocked = true;
    const std::uint32_t count = matching_.DeleteQuotes(i);
    records_.push_back(
        MakeRecord(now, Actor::kExchange,
                   ProtectionActed{.participant = i, .deleted_quotes = count}));
    Respond(now, i, QuotesDeleted{.count = count});
    Flush(participant.connection, sink);
    Publish(now, sink);
  }
  for (ConnectionId i = 0; i < connections_.size(); ++i)
    if (connections_[i].open && connections_[i].overflowed) Close(now, i, sink);
}

void Exchange::Flush(ConnectionId connection, ExchangeSink& sink) {
  OutputQueue& output = connections_[connection].output;
  for (;;) {
    const auto bytes = output.Next();
    if (bytes.empty()) return;
    const std::size_t taken = sink.Send(connection, bytes);
    const bool took_all = taken == bytes.size();
    output.Remove(taken);
    if (!took_all) return;
  }
}

void Exchange::Publish(TimeNs now, ExchangeSink& sink) {
  if (request_) sink.Journal(MakeRecord(now, Actor::kExchange, *request_));
  request_.reset();
  for (Record& record : records_) {
    record.time = now;
    sink.Journal(record);
  }
  records_.clear();
  future_feed_.Publish(now, sink);
  options_feed_.Publish(now, sink);
}

void Exchange::RejectAndClose(TimeNs now, ConnectionId connection,
                              std::uint32_t request_seq, RejectReason reason,
                              ExchangeSink& sink) {
  Connection& c = connections_[connection];
  if (c.participant != kNobody) {
    RespondReject(now, c.participant, request_seq, reason);
  } else {
    // The number 0, because server messages are numbered per participant.
    AddOutput(now, c,
              AsBytes(Reject{.header = HeaderFor<Reject>(0, ToWire(now)),
                             .request_seq = request_seq,
                             .reason = reason}));
  }
  Close(now, connection, sink);
}

void Exchange::Close(TimeNs now, ConnectionId connection, ExchangeSink& sink) {
  Flush(connection, sink);
  sink.Close(connection);
  EndConnection(now, connection, sink);
}

void Exchange::EndConnection(TimeNs now, ConnectionId connection,
                             ExchangeSink& sink) {
  Connection& c = connections_[connection];
  c.open = false;
  c.output.Clear();
  if (c.participant == kNobody) return;

  EndSession(participants_[c.participant]);
  for (std::size_t i = deferred_.size(); i > 0; --i) {
    const DeferredOrder order = deferred_.front();
    deferred_.pop_front();
    if (order.participant != c.participant) deferred_.push_back(order);
  }
  matching_.DeleteEverything(c.participant);
  records_.push_back(MakeRecord(
      now, Actor::kExchange, ConnectionChange{.participant = c.participant}));
  Publish(now, sink);
}

void Exchange::EndSession(Participant& participant) {
  participant.connection = kNobody;
  participant.rejects_in_a_row = 0;
  participant.protection_window = 0;
  participant.quotes_blocked = false;
  ResetProtectionCount(participant);
}

void Exchange::Restart(TimeNs now, ExchangeSink& sink) {
  ++epoch_;
  for (ConnectionId i = 0; i < connections_.size(); ++i) {
    if (!connections_[i].open) continue;
    sink.Close(i);
    connections_[i].open = false;
    if (connections_[i].participant == kNobody) continue;
    records_.push_back(MakeRecord(
        now, Actor::kExchange,
        ConnectionChange{.participant = connections_[i].participant}));
  }
  for (Participant& p : participants_) {
    EndSession(p);
    p.window.Clear();
    p.last_client_order_id = 0;
  }
  deferred_.clear();
  StartEpoch(now);
  Publish(now, sink);
}

// Timers

TimeNs Exchange::NextTimer() const {
  TimeNs next =
      std::min({future_feed_.next_heartbeat(), future_feed_.next_snapshot(),
                options_feed_.next_heartbeat(), options_feed_.next_snapshot()});
  for (const Connection& c : connections_) {
    if (!c.open) continue;
    next = std::min(next, c.last_received + kSilenceLimit);
    if (c.participant != kNobody)
      next = std::min(next, c.last_sent + kHeartbeatAfter);
  }
  return next;
}

void Exchange::OnTimer(TimeNs now, ExchangeSink& sink) {
  for (const Product channel : {Product::kFuture, Product::kOptions}) {
    FeedPublisher& feed =
        channel == Product::kFuture ? future_feed_ : options_feed_;
    if (feed.next_heartbeat() <= now) return feed.SendHeartbeat(now, sink);
    if (feed.next_snapshot() <= now) return SendSnapshot(now, channel, sink);
  }
  for (ConnectionId i = 0; i < connections_.size(); ++i) {
    const Connection& c = connections_[i];
    if (!c.open) continue;
    if (c.last_received + kSilenceLimit <= now) return Close(now, i, sink);
    if (c.participant != kNobody && c.last_sent + kHeartbeatAfter <= now) {
      Respond(now, c.participant, ServerHeartbeat{});
      return Finish(now, sink);
    }
  }
}

void Exchange::SendSnapshot(TimeNs now, Product channel, ExchangeSink& sink) {
  FeedPublisher& feed =
      channel == Product::kFuture ? future_feed_ : options_feed_;
  feed.SendSnapshot(now, book(channel), sink);
}

}  // namespace strikeline
