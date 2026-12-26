#include "maker/hot_path.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

#include "base/time.h"
#include "base/types.h"
#include "book/order_book.h"
#include "feed/feed_handler.h"
#include "journal/records.h"
#include "maker/maker_config.h"
#include "maker/order_state.h"
#include "maker/path_messages.h"
#include "maker/quoter.h"
#include "maker/risk.h"
#include "pricing/contracts.h"
#include "pricing/vol_surface.h"
#include "protocol/order_messages.h"
#include "protocol/wire.h"

namespace strikeline {

HotPath::HotPath(const MakerConfig& config, const ExchangeRules& rules,
                 const Contracts& contracts, TimeNs now)
    : config_(config),
      rules_(rules),
      contracts_(contracts),
      feed_({.channel = Product::kFuture,
             .option_count = contracts.option_count(),
             .silence_limit = config.silence_limit * rules.heartbeat_interval},
            now),
      orders_(contracts.option_count()),
      budget_({.limit = rules.throttle_limit,
               .window = rules.throttle_window,
               .jitter_allowance = config.jitter_allowance,
               .backoff = config.throttle_backoff}),
      quoter_(config, rules.max_quote_entries, contracts),
      edge_rate_(config.initial_edge_rate),
      limits_(config.max_delta, config.max_vega),
      blind_since_(now) {
  prices_.reserve(contracts.option_count());
}

MakerState HotPath::state() const {
  if (kill_reason_) return MakerState::kKilled;
  if (!IsOnline()) return MakerState::kOffline;
  if (!surface_) return MakerState::kNoSurface;
  if (is_blocked_) return MakerState::kBlocked;
  if (!has_sight_) return MakerState::kBlind;
  return is_in_ ? MakerState::kQuoting : MakerState::kOut;
}

// The market

void HotPath::ReadFuture() {
  const OrderBook& book = feed_.book();
  const OrderBook::Slot bid = book.Front(kFutureId, Side::kBid);
  const OrderBook::Slot ask = book.Front(kFutureId, Side::kAsk);
  future_is_valid_ = false;
  if (bid == OrderBook::kNoSlot || ask == OrderBook::kNoSlot) return;
  const Price best_bid = book.order(bid).price;
  const Price best_ask = book.order(ask).price;
  const std::int64_t low = best_bid.units();
  const std::int64_t high = best_ask.units();
  if (high - low > config_.max_future_spread * TickOf(Product::kFuture)) return;
  future_is_valid_ = true;
  best_bid_ = best_bid;
  best_ask_ = best_ask;
  const Price middle(static_cast<std::int32_t>((low + high) / 2));
  if (middle == future_) return;
  future_ = middle;
  prices_are_old_ = true;
}

void HotPath::NoticeSight(TimeNs now) {
  if (!SeesMarket()) {
    if (blind_since_ == kNever) blind_since_ = now;
    return;
  }
  if (blind_since_ == kNever) return;
  blind_since_ = kNever;
  blindness_is_done_ = false;
  has_sight_ = true;
  policy_is_due_ = true;
}

void HotPath::NoticeOldCurves(TimeNs now) {
  if (!surface_) return;
  for (std::size_t i = 0; i < contracts_.expiries().size(); ++i) {
    const TimeNs end = surface_->good_until[i];
    const bool is_old = now >= end;
    if (is_old != is_old_[i]) policy_is_due_ = true;
    is_old_[i] = is_old;
    if (!is_old) WakeAt(end);
  }
}

void HotPath::Reprice(const VolSurface& surface) {
  prices_.clear();
  for (std::size_t i = 1; i <= contracts_.option_count(); ++i) {
    prices_.push_back(
        PriceOption(contracts_, contracts_.option(static_cast<InstrumentId>(i)),
                    surface, future_.units()));
  }
  prices_are_old_ = false;
  MeasureRisk();
}

void HotPath::MeasureRisk() {
  exposure_ = MeasureExposure(orders_, prices_);
  limits_.Update(exposure_);
  policy_is_due_ = true;
}

Quoter::Situation HotPath::SituationAt(TimeNs now) const {
  return {.now = now,
          .prices = prices_,
          .exposure = exposure_,
          .limits = limits_,
          .orders = orders_,
          .budget = budget_,
          .edge_rate = edge_rate_.At(now),
          .is_old = is_old_};
}

OrderState::Quote HotPath::WantedQuote(InstrumentId option, Side side) const {
  if (prices_.empty()) return {};
  return quoter_.Wanted(SituationAt(0), option, side);
}

void HotPath::TryToStart(TimeNs now) {
  if (is_in_ || state() != MakerState::kOut) return;
  const std::uint32_t needed = quoter_.messages_to_start();
  if (budget_.Available(now) < needed) {
    WakeAt(budget_.WhenAvailable(now, needed));
    return;
  }
  is_in_ = true;
  policy_is_due_ = true;
}

void HotPath::Kill(KillReason reason) {
  if (!kill_reason_) kill_reason_ = reason;
}

// A connection has ended or begins. The positions and the reasons that do not
// depend on it stay.
void HotPath::Reset() {
  orders_.OnDisconnected();
  quoter_.OnDisconnected();
  decoder_.Reset();
  is_connected_ = false;
  is_closing_ = false;
  is_logged_on_ = false;
  next_seq_ = 1;
  protection_ = Request::kNotNeeded;
  reactivation_ = Request::kNotNeeded;
  is_blocked_ = false;
  is_in_ = false;
  delete_again_at_ = kNever;
}

// Responses

bool HotPath::OnResponse(TimeNs now, std::span<const std::byte> message) {
  switch (Load<MessageHeader>(message).type) {
    case MessageType::kServerHeartbeat:
      return true;
    case MessageType::kLogonAck:
      return OnLogonAck(now, Load<LogonAck>(message));
    case MessageType::kReject:
      return OnReject(now, Load<Reject>(message));
    default:
      break;
  }
  if (!is_logged_on_) return false;
  policy_is_due_ = true;
  switch (Load<MessageHeader>(message).type) {
    case MessageType::kAck:
      return OnAck(Load<Ack>(message));
    case MessageType::kMassQuoteAck:
      return OnQuoteAck(now, message);
    case MessageType::kOrderAck:
      return orders_.OnOrderAck(Load<OrderAck>(message));
    case MessageType::kOrderDone:
      return orders_.OnOrderDone(Load<OrderDone>(message));
    case MessageType::kFill:
      return OnFill(now, Load<Fill>(message));
    case MessageType::kQuotesDeleted:
      is_blocked_ = true;
      is_in_ = false;
      reactivation_ = Request::kNeeded;
      reactivate_at_ = now + config_.protection_pause;
      return orders_.OnQuotesDeleted(Load<QuotesDeleted>(message));
    default:
      return false;
  }
}

bool HotPath::OnLogonAck(TimeNs now, const LogonAck& message) {
  is_logged_on_ = true;
  if (!untold_orders_) untold_orders_.emplace();
  budget_.OnLogon(now, message.window_used);
  if (config_.protection_window > 0) protection_ = Request::kNeeded;
  // With other rules than expected, no limit could be kept.
  return orders_.OnLogonAck(message) &&
         message.throttle_limit == rules_.throttle_limit &&
         message.throttle_window_ns ==
             static_cast<std::uint64_t>(rules_.throttle_window) &&
         message.max_quote_entries == rules_.max_quote_entries;
}

bool HotPath::OnAck(const Ack& message) {
  MessageType answered{};
  if (!orders_.OnAck(message, answered)) return false;
  if (answered == MessageType::kDeleteAllQuotes) {
    delete_again_at_ = kNever;
    is_deleted_for_good_ =
        kill_deadline_ != kNever && orders_.deletes_in_flight() == 0;
  } else if (answered == MessageType::kSetProtection) {
    protection_ = Request::kNotNeeded;
  } else {
    reactivation_ = Request::kNotNeeded;
    is_blocked_ = false;
  }
  return true;
}

bool HotPath::OnReject(TimeNs now, const Reject& message) {
  constexpr TimeNs kRepeatDelay = kMillisecond;
  policy_is_due_ = true;
  if (message.reason == RejectReason::kSequence) {
    Kill(KillReason::kSequence);
    return true;
  }
  MessageType answered{};
  if (!orders_.OnReject(message, answered)) return false;
  // The quotes left before the news that protection has acted.
  if (message.reason == RejectReason::kQuotesBlocked)
    return answered == MessageType::kMassQuote && is_blocked_;
  if (message.reason != RejectReason::kThrottled) return false;
  budget_.OnThrottled(now);
  if (answered == MessageType::kDeleteAllQuotes)
    delete_again_at_ = now + kRepeatDelay;
  if (answered == MessageType::kSetProtection) protection_ = Request::kNeeded;
  if (answered == MessageType::kReactivateQuotes)
    reactivation_ = Request::kNeeded;
  return true;
}

bool HotPath::OnQuoteAck(TimeNs now, std::span<const std::byte> message) {
  const auto ack = Load<MassQuoteAck>(message);
  const bool is_possible = orders_.OnMassQuoteAck(
      ack, message.subspan(sizeof(MassQuoteAck), ack.entry_count));
  for (const OrderState::RejectedSide& side : orders_.rejected_sides())
    quoter_.OnRejected(now, side);
  if (const std::uint64_t count = orders_.new_order_count(); count > 0) {
    if (!untold_orders_ || untold_orders_->empty())
      untold_orders_ = {.first = ack.first_order_id};
    untold_orders_->last = ack.first_order_id + count - 1;
  }
  return is_possible;
}

bool HotPath::OnFill(TimeNs now, const Fill& message) {
  const std::uint32_t last_fill = orders_.last_fill_seq();
  const bool is_possible = orders_.OnFill(message);
  if (prices_.empty() || orders_.last_fill_seq() == last_fill)
    return is_possible;
  MeasureRisk();
  const bool is_resent = (message.header.flags & kResent) != 0;
  if (is_possible && !is_resent && message.is_quote != 0) {
    const double value = prices_[message.instrument - std::size_t{1}].value;
    const double sign = message.side == Side::kBid ? 1 : -1;
    const double edge = sign * (value - message.price.units()) * message.qty;
    if (edge > 0) edge_rate_.OnTrade(now, edge);
  }
  return is_possible;
}

ResponseReceived HotPath::Summarise(std::span<const std::byte> message) const {
  const auto header = Load<MessageHeader>(message);
  ResponseReceived summary{
      .seq = header.seq,
      .message_type = static_cast<std::uint8_t>(header.type)};
  if (!LengthFitsType(message)) return summary;
  switch (header.type) {
    case MessageType::kAck:
      summary.request_seq = Load<Ack>(message).request_seq;
      break;
    case MessageType::kMassQuoteAck:
      summary.request_seq = Load<MassQuoteAck>(message).request_seq;
      break;
    case MessageType::kOrderAck:
      summary.request_seq = Load<OrderAck>(message).request_seq;
      break;
    case MessageType::kReject: {
      const auto reject = Load<Reject>(message);
      summary.request_seq = reject.request_seq;
      summary.code = static_cast<std::uint8_t>(reject.reason);
      break;
    }
    case MessageType::kFill: {
      const auto fill = Load<Fill>(message);
      if (fill.instrument > contracts_.option_count()) break;
      summary.instrument = fill.instrument;
      summary.position =
          static_cast<std::int32_t>(orders_.position(fill.instrument));
      break;
    }
    default:
      break;
  }
  return summary;
}

}  // namespace strikeline
