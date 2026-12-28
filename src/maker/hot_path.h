#ifndef STRIKELINE_MAKER_HOT_PATH_H_
#define STRIKELINE_MAKER_HOT_PATH_H_

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <type_traits>
#include <vector>

#include "base/check.h"
#include "base/time.h"
#include "base/types.h"
#include "feed/feed_handler.h"
#include "journal/records.h"
#include "maker/edge_rate.h"
#include "maker/feed_journal.h"
#include "maker/maker_config.h"
#include "maker/message_budget.h"
#include "maker/order_state.h"
#include "maker/path_messages.h"
#include "maker/quoter.h"
#include "maker/risk.h"
#include "pricing/black76.h"
#include "pricing/contracts.h"
#include "pricing/vol_surface.h"
#include "protocol/feed_messages.h"
#include "protocol/order_messages.h"
#include "protocol/stream_decoder.h"
#include "protocol/wire.h"

namespace strikeline {

// Why the market maker does not quote: the first of these that applies.
enum class MakerState : std::uint8_t {
  kKilled,
  kOffline,    // no connection, or fills or settings are still missing
  kNoSurface,  // the volatility of some expiry is unknown
  kBlocked,    // the exchange's protection has acted
  kBlind,      // the future's feed has a gap for longer than allowed
  kOut,        // all quotes are deleted, and too few messages are available
  kQuoting,
};

enum class KillReason : std::uint8_t {
  kPriceTooFar = 1,        // from the option's value
  kSequence = 2,           // the exchange has missed a message
  kImpossibleMessage = 3,  // it contradicts what this program knows
  kOperator = 4,
};

// The part of the market maker that trades. It follows the future's feed,
// prices the options, quotes them, and hedges.
//
// It has no clock and does no input or output of its own. Everything that it
// does goes to a sink with these functions:
//
//   void Send(std::span<const std::byte> message);  one message to the exchange
//   void SendNow();  the messages so far must not wait for later ones. Also at
//                    the end of each event
//   void CloseConnection();
//   bool SendOwnOrders(const OwnOrders& orders);  to FitPath; false: no room
//   void LoseOwnOrders();  to FitPath: until the next SendOwnOrders, this
//                          program may have orders that it does not know
//   void Journal(const Record& record);
//
// `now` must never go backwards. Each event first changes the state. Then
// Continue() does whatever the state allows, in one fixed order. So it does not
// matter in which order the reasons to wait come and go.
class HotPath {
 public:
  // CheckMakerConfig must accept the configuration.
  HotPath(const MakerConfig& config, const ExchangeRules& rules,
          const Contracts& contracts, TimeNs now);

  // Events
  template <class Sink>
  void OnFeedPacket(TimeNs now, FeedStream stream,
                    std::span<const std::byte> packet, Sink& sink);
  template <class Sink>
  void OnSurface(TimeNs now, const SurfaceUpdate& update, Sink& sink);
  template <class Sink>
  void OnTimer(TimeNs now, Sink& sink);
  [[nodiscard]] TimeNs NextTimer() const {
    return std::min(wake_, feed_.NextTimer());
  }
  // The operator stops the market maker.
  template <class Sink>
  void OnKill(TimeNs now, Sink& sink);

  // The connection to the exchange
  template <class Sink>
  void OnConnected(TimeNs now, Sink& sink);
  // Any part of the byte stream.
  template <class Sink>
  void OnOrderBytes(TimeNs now, std::span<const std::byte> bytes, Sink& sink);
  template <class Sink>
  void OnDisconnected(TimeNs now, Sink& sink);
  // After a kill switch it stays away.
  [[nodiscard]] bool wants_connection() const { return !kill_reason_; }

  [[nodiscard]] MakerState state() const;
  [[nodiscard]] std::optional<KillReason> kill_reason() const {
    return kill_reason_;
  }
  // After a kill switch: the exchange has confirmed that no quote is left.
  [[nodiscard]] bool is_deleted_for_good() const {
    return is_deleted_for_good_;
  }
  [[nodiscard]] const FeedHandler& feed() const { return feed_; }
  [[nodiscard]] const OrderState& orders() const { return orders_; }
  [[nodiscard]] const MessageBudget& budget() const { return budget_; }
  [[nodiscard]] const Exposure& exposure() const { return exposure_; }
  [[nodiscard]] bool keeps_a_message() const {
    return KeepsAMessage(quoter_.policy());
  }
  [[nodiscard]] std::span<const OptionPrice> prices() const { return prices_; }
  // The quote that it would like to have there, with a quantity of 0 if none,
  // as before it knows prices.
  [[nodiscard]] OrderState::Quote WantedQuote(InstrumentId option,
                                              Side side) const;

 private:
  // A setting that the exchange has to confirm.
  enum class Request : std::uint8_t { kNotNeeded, kNeeded, kSent };

  // State. None of these sends anything.
  [[nodiscard]] bool SeesMarket() const {
    return feed_.state() == FeedState::kInSync && !feed_.silent() &&
           future_is_valid_;
  }
  [[nodiscard]] bool IsOnline() const {
    return is_logged_on_ && !is_closing_ && orders_.position_is_certain() &&
           protection_ == Request::kNotNeeded;
  }
  void ReadFuture();
  void NoticeSight(TimeNs now);
  void NoticeOldCurves(TimeNs now);
  void Reprice(const VolSurface& surface);
  void MeasureRisk();
  // Quotes again if all conditions hold, or notes when to try.
  void TryToStart(TimeNs now);
  void WakeAt(TimeNs time) { wake_ = std::min(wake_, time); }
  [[nodiscard]] Quoter::Situation SituationAt(TimeNs now) const;
  void Reset();
  // Nothing more is sent or received on this connection.
  template <class Sink>
  void Close(Sink& sink);
  void Kill(KillReason reason);

  // Responses. Each returns false if the message is impossible.
  [[nodiscard]] bool OnResponse(TimeNs now, std::span<const std::byte> message);
  [[nodiscard]] bool OnLogonAck(TimeNs now, const LogonAck& message);
  [[nodiscard]] bool OnAck(const Ack& message);
  [[nodiscard]] bool OnReject(TimeNs now, const Reject& message);
  [[nodiscard]] bool OnFill(TimeNs now, const Fill& message);
  [[nodiscard]] bool OnQuoteAck(TimeNs now, std::span<const std::byte> message);
  [[nodiscard]] ResponseReceived Summarise(
      std::span<const std::byte> message) const;

  // Actions, in the order in which Continue() considers them.
  template <class Sink>
  void Continue(TimeNs now, Sink& sink);
  template <class Sink>
  void TellOwnOrders(Sink& sink);
  template <class Sink>
  void RepeatDeletion(TimeNs now, Sink& sink);
  template <class Sink>
  void SendSettings(TimeNs now, Sink& sink);
  template <class Sink>
  void ActOnBlindness(TimeNs now, Sink& sink);
  template <class Sink>
  void SendHedge(TimeNs now, Sink& sink);
  template <class Sink>
  void RunPolicy(TimeNs now, Sink& sink);
  template <class Sink>
  void SendPlan(TimeNs now, const QuotePlan& plan, Sink& sink);
  // The first `urgent` entries must not wait for the others.
  template <class Sink>
  void SendQuotes(TimeNs now, std::span<const QuoteEntry> entries,
                  std::size_t urgent, Sink& sink);
  template <class Sink>
  void SendDeleteAll(TimeNs now, Sink& sink);
  template <class Sink>
  void DeleteForGood(TimeNs now, Sink& sink);
  template <class Sink>
  void KeepAlive(TimeNs now, Sink& sink);

  // Whether this price is so far from the value that something must be wrong.
  [[nodiscard]] bool IsTooFar(InstrumentId option, Price price) const {
    return std::abs(prices_[IndexOf(option)].value - price.units()) >
           config_.price_collar;
  }
  // Every request but Logon and Heartbeat.
  template <class Sink>
  void NoteRequest(TimeNs now, MessageType type, Sink& sink);
  template <class Message, class Sink>
  void Send(TimeNs now, Message message, Sink& sink);
  template <class Body, class Sink>
  void Write(TimeNs now, const Body& body, Sink& sink) {
    sink.Journal(MakeRecord(now, Actor::kHotPath, body));
  }

  MakerConfig config_;
  ExchangeRules rules_;
  Contracts contracts_;

  // The market
  FeedHandler feed_;
  std::optional<SurfaceUpdate> surface_;
  std::array<bool, kMaxExpiries> is_old_{};  // the curve of the expiry
  std::vector<OptionPrice> prices_;          // empty until all is known
  // The future's best prices after the last whole transaction in which they
  // were valid, and their middle
  Price best_bid_ = {};
  Price best_ask_ = {};
  Price future_ = {};
  bool future_is_valid_ = false;
  bool prices_are_old_ = false;

  // Quotes and positions
  OrderState orders_;
  std::optional<OwnOrders> untold_orders_;  // FitPath does not know them yet
  MessageBudget budget_;
  Quoter quoter_;
  EdgeRate edge_rate_;
  Exposure exposure_;
  RiskLimits limits_;
  TimeNs policy_wake_ = kNever;
  bool policy_is_due_ = false;

  // The connection
  StreamDecoder decoder_{Sender::kExchange};
  TimeNs last_sent_ = 0;
  TimeNs last_received_ = 0;
  TimeNs reactivate_at_ = 0;
  std::uint32_t next_seq_ = 1;
  bool is_connected_ = false;
  bool is_closing_ = false;
  bool is_logged_on_ = false;
  Request protection_ = Request::kNotNeeded;
  Request reactivation_ = Request::kNotNeeded;

  TimeNs blind_since_;               // kNever: sees the market
  TimeNs delete_again_at_ = kNever;  // after a rejection
  TimeNs kill_deadline_ = kNever;    // for the exchange's answer
  TimeNs wake_ = kNever;

  // Conditions for quoting that no other member shows
  std::optional<KillReason> kill_reason_;
  bool is_blocked_ = false;
  bool has_sight_ = false;
  bool is_in_ = false;

  bool blindness_is_done_ = false;  // the action for it has been taken
  bool is_deleted_for_good_ = false;
  std::optional<MakerState> written_state_;  // to the journal
};

// Implementation details below.

template <class Sink>
void HotPath::OnFeedPacket(TimeNs now, FeedStream stream,
                           std::span<const std::byte> packet, Sink& sink) {
  const FeedUpdate update = FeedJournal(Actor::kHotPath, Product::kFuture, sink)
                                .OnPacket(now, stream, packet, feed_);
  if (update.book_ready) ReadFuture();
  Continue(now, sink);
}

template <class Sink>
void HotPath::OnSurface(TimeNs now, const SurfaceUpdate& update, Sink& sink) {
  surface_ = update;
  prices_are_old_ = true;
  Continue(now, sink);
}

template <class Sink>
void HotPath::OnTimer(TimeNs now, Sink& sink) {
  FeedJournal(Actor::kHotPath, Product::kFuture, sink).OnTimer(now, feed_);
  Continue(now, sink);
  // Otherwise the caller would never get past this moment.
  SL_CHECK(NextTimer() > now);
}

template <class Sink>
void HotPath::OnKill(TimeNs now, Sink& sink) {
  Kill(KillReason::kOperator);
  Continue(now, sink);
}

template <class Sink>
void HotPath::OnConnected(TimeNs now, Sink& sink) {
  Reset();
  is_connected_ = true;
  last_received_ = now;
  Send(now,
       Logon{.participant = rules_.participant,
             .last_fill_seq = orders_.last_fill_seq()},
       sink);
  Continue(now, sink);
}

template <class Sink>
void HotPath::OnDisconnected(TimeNs now, Sink& sink) {
  if (orders_.HasRequestsInFlight()) sink.LoseOwnOrders();
  Reset();
  Continue(now, sink);
}

template <class Sink>
void HotPath::OnOrderBytes(TimeNs now, std::span<const std::byte> bytes,
                           Sink& sink) {
  last_received_ = now;
  const bool is_readable =
      decoder_.Feed(bytes, [&](std::span<const std::byte> message) {
        const bool is_possible =
            LengthFitsType(message) && OnResponse(now, message);
        // Orders of others may lie between those of two answers.
        TellOwnOrders(sink);
        if (Load<MessageHeader>(message).type != MessageType::kServerHeartbeat)
          Write(now, Summarise(message), sink);
        return is_possible;
      });
  if (!is_readable) Kill(KillReason::kImpossibleMessage);
  Continue(now, sink);
}

template <class Sink>
void HotPath::TellOwnOrders(Sink& sink) {
  // After the loss of an answer, only the next logon makes the news complete.
  if (is_logged_on_ && untold_orders_ && sink.SendOwnOrders(*untold_orders_))
    untold_orders_.reset();
}

template <class Sink>
void HotPath::Continue(TimeNs now, Sink& sink) {
  wake_ = kNever;
  NoticeSight(now);
  NoticeOldCurves(now);
  TellOwnOrders(sink);
  if (prices_are_old_ && surface_ && future_ != Price()) {
    Reprice(surface_->surface);
    Write(now, Repriced{.packet = feed_.next_seq() - 1, .future = future_},
          sink);
  }
  if (is_logged_on_ && !is_closing_ && !kill_reason_) {
    RepeatDeletion(now, sink);
    SendSettings(now, sink);
    if (!SeesMarket()) ActOnBlindness(now, sink);
    TryToStart(now);
    if (IsOnline() && SeesMarket()) SendHedge(now, sink);
    if (state() == MakerState::kQuoting && SeesMarket()) RunPolicy(now, sink);
    // The policy may have deleted everything.
    TryToStart(now);
  }
  if (is_connected_ && !is_closing_ && kill_reason_) DeleteForGood(now, sink);
  if (is_connected_ && !is_closing_) KeepAlive(now, sink);
  if (state() != written_state_) {
    written_state_ = state();
    edge_rate_.SetQuoting(now, state() == MakerState::kQuoting);
    Write(now, MakerStateChange{static_cast<std::uint32_t>(state())}, sink);
    if (kill_reason_)
      Write(now, KillSwitch{static_cast<std::uint32_t>(*kill_reason_)}, sink);
  }
  sink.SendNow();
}

// Until it is accepted, whatever else happens and without regard to the limit.
// Without it, quotes could stay that the policy believes to be deleted.
template <class Sink>
void HotPath::RepeatDeletion(TimeNs now, Sink& sink) {
  if (delete_again_at_ == kNever || !orders_.HasRoomToDelete()) return;
  if (now >= delete_again_at_) {
    SendDeleteAll(now, sink);
    if (quoter_.policy() != Policy::kDeleteRequote) is_in_ = false;
  } else {
    WakeAt(delete_again_at_);
  }
}

template <class Sink>
void HotPath::SendSettings(TimeNs now, Sink& sink) {
  // After all missed fills, so that the position is certain first.
  const bool wants_protection =
      protection_ == Request::kNeeded && orders_.position_is_certain();
  const bool wants_reactivation = reactivation_ == Request::kNeeded;
  if (wants_reactivation && now < reactivate_at_) {
    WakeAt(reactivate_at_);
    return;
  }
  if ((!wants_protection && !wants_reactivation) || orders_.Room() == 0) return;
  if (budget_.Available(now) == 0) {
    WakeAt(budget_.WhenAvailable(now, 1));
    return;
  }
  if (wants_protection) {
    orders_.OnOtherSent(next_seq_, MessageType::kSetProtection);
    Send(now,
         SetProtection{
             .window_ns = static_cast<std::uint64_t>(config_.protection_window),
             .volume_limit = static_cast<Qty>(config_.protection_volume)},
         sink);
    protection_ = Request::kSent;
  } else {
    orders_.OnOtherSent(next_seq_, MessageType::kReactivateQuotes);
    Send(now, ReactivateQuotes{}, sink);
    reactivation_ = Request::kSent;
  }
}

template <class Sink>
void HotPath::ActOnBlindness(TimeNs now, Sink& sink) {
  // The other line often fills the gap soon.
  const TimeNs deadline = blind_since_ + config_.gap_grace;
  if (now < deadline) {
    WakeAt(deadline);
    return;
  }
  const GapAction action = GapActionOf(config_);
  if (action == GapAction::kDelete) has_sight_ = false;
  if (blindness_is_done_) return;
  if (action == GapAction::kWiden && state() == MakerState::kQuoting) {
    blindness_is_done_ = true;
    SendPlan(now, quoter_.PlanWide(SituationAt(now)), sink);
  }
  if (action != GapAction::kDelete || !orders_.HasQuotes() ||
      !orders_.HasRoomToDelete()) {
    return;
  }
  if (budget_.Available(now) == 0) {
    WakeAt(budget_.WhenAvailable(now, 1));
    return;
  }
  blindness_is_done_ = true;
  SendDeleteAll(now, sink);
  is_in_ = false;
}

// Before the quotes, because a policy that always finds something to improve
// would leave no message for the hedge.
template <class Sink>
void HotPath::SendHedge(TimeNs now, Sink& sink) {
  if (orders_.hedge_in_flight() || prices_.empty()) return;
  const auto hedge =
      FindHedge(exposure_.delta, config_.hedge_band, best_bid_, best_ask_);
  if (!hedge || orders_.Room() == 0) return;
  // The last message is for deleting quotes.
  if (budget_.Available(now) < 2) {
    WakeAt(budget_.WhenAvailable(now, 2));
    return;
  }
  const ClientOrderId id = orders_.NextOrderId();
  orders_.OnHedgeSent(next_seq_, id, hedge->side, hedge->qty);
  Send(now,
       NewOrder{.client_order_id = id,
                .price = hedge->price,
                .qty = hedge->qty,
                .instrument = kFutureId,
                .side = hedge->side,
                .tif = TimeInForce::kImmediateOrCancel},
       sink);
  Write(now,
        HedgeSent{.net_delta = exposure_.delta,
                  .price = hedge->price,
                  .qty = hedge->qty,
                  .side = hedge->side},
        sink);
}

template <class Sink>
void HotPath::RunPolicy(TimeNs now, Sink& sink) {
  if (now >= policy_wake_) policy_is_due_ = true;
  if (policy_is_due_) {
    const QuotePlan plan = quoter_.Plan(SituationAt(now));
    SendPlan(now, plan, sink);
    if (plan.deletes_all) {
      if (quoter_.policy() == Policy::kDeleteRequote) {
        // Every side counts as empty now.
        SendPlan(now, quoter_.Plan(SituationAt(now)), sink);
      } else {
        is_in_ = false;
      }
    }
  }
  WakeAt(policy_wake_);
}

template <class Sink>
void HotPath::SendPlan(TimeNs now, const QuotePlan& plan, Sink& sink) {
  const std::size_t entries = rules_.max_quote_entries;
  const std::size_t messages =
      plan.deletes_all ? 1 : (plan.entries.size() + entries - 1) / entries;
  if (messages > 0 || plan.needs_messages) {
    Write(now,
          PolicyRun{.urgent = plan.urgent,
                    .available = budget_.Available(now),
                    .messages = static_cast<std::uint32_t>(messages),
                    .policy = static_cast<std::uint8_t>(quoter_.policy()),
                    .deletes_all =
                        plan.deletes_all ? std::uint8_t{1} : std::uint8_t{0}},
          sink);
  }
  if (plan.deletes_all) {
    SendDeleteAll(now, sink);
  } else {
    SendQuotes(now, plan.entries, plan.urgent_entries, sink);
  }
  policy_is_due_ = false;
  policy_wake_ = plan.next_retry;
  if (plan.needs_messages) {
    policy_wake_ = std::min(
        policy_wake_, budget_.WhenAvailable(now, budget_.Available(now) + 1));
  }
}

template <class Sink>
void HotPath::SendQuotes(TimeNs now, std::span<const QuoteEntry> entries,
                         std::size_t urgent, Sink& sink) {
  bool is_first = true;
  while (!entries.empty()) {
    const auto part =
        entries.first(std::min(entries.size(), rules_.max_quote_entries));
    entries = entries.subspan(part.size());
    for (const QuoteEntry& entry : part) {
      for (const Side side : kSides) {
        const bool is_bid = side == Side::kBid;
        const Price price = is_bid ? entry.bid_price : entry.ask_price;
        const Qty qty = is_bid ? entry.bid_qty : entry.ask_qty;
        // A side that is not selected or is deleted has the quantity 0.
        if (qty == 0 || !IsTooFar(entry.instrument, price)) continue;
        Write(now,
              PriceBlocked{.value = prices_[IndexOf(entry.instrument)].value,
                           .price = price,
                           .instrument = entry.instrument,
                           .side = side},
              sink);
        Kill(KillReason::kPriceTooFar);
        return;
      }
    }
    std::array<std::byte, kMaxMessageBytes> message{};
    const std::size_t size = sizeof(MassQuote) + part.size_bytes();
    const MassQuote head{.header = HeaderFor<MassQuote>(
                             next_seq_, static_cast<std::uint64_t>(now), size),
                         .entry_count = static_cast<std::uint8_t>(part.size())};
    std::memcpy(message.data(), &head, sizeof(head));
    std::memcpy(message.data() + sizeof(head), part.data(), part.size_bytes());
    sink.Send(std::span<const std::byte>(message).first(size));
    // The first message replaces the worst quotes. The others that lose money
    // leave together, and the rest does not delay them.
    const bool is_last_urgent = urgent > 0 && urgent <= part.size();
    urgent -= std::min(urgent, part.size());
    if (is_first || is_last_urgent) sink.SendNow();
    is_first = false;
    orders_.OnMassQuoteSent(next_seq_, part);
    for (const QuoteEntry& entry : part) {
      Write(now,
            QuoteSent{.seq = next_seq_,
                      .bid_price = entry.bid_price,
                      .bid_qty = entry.bid_qty,
                      .ask_price = entry.ask_price,
                      .ask_qty = entry.ask_qty,
                      .instrument = entry.instrument,
                      .sides = entry.sides},
            sink);
    }
    NoteRequest(now, MessageType::kMassQuote, sink);
  }
}

template <class Sink>
void HotPath::SendDeleteAll(TimeNs now, Sink& sink) {
  orders_.OnDeleteAllSent(next_seq_);
  Send(now, DeleteAllQuotes{}, sink);
  delete_again_at_ = kNever;
}

// The kill switch has acted: only the deletion of all quotes is left to do. If
// the exchange does not confirm it, or its answers can no longer be read, the
// end of the connection deletes them.
template <class Sink>
void HotPath::DeleteForGood(TimeNs now, Sink& sink) {
  constexpr TimeNs kPatience = 100 * kMillisecond;
  if (is_deleted_for_good_) return;
  if (kill_deadline_ == kNever) {
    kill_deadline_ = now + kPatience;
    delete_again_at_ = now;
  }
  const bool must_send = now >= delete_again_at_;
  if (!is_logged_on_ || now >= kill_deadline_ ||
      (must_send && !orders_.HasRoomToDelete())) {
    Close(sink);
    return;
  }
  if (must_send) SendDeleteAll(now, sink);
  if (decoder_.is_broken()) {
    Close(sink);
    return;
  }
  WakeAt(std::min(delete_again_at_, kill_deadline_));
}

template <class Sink>
void HotPath::KeepAlive(TimeNs now, Sink& sink) {
  constexpr TimeNs kHeartbeatInterval = kSecond;
  constexpr TimeNs kLongestSilence = 3 * kSecond;
  if (now - last_received_ >= kLongestSilence) {
    Close(sink);
    return;
  }
  WakeAt(last_received_ + kLongestSilence);
  if (!is_logged_on_) return;
  if (now - last_sent_ >= kHeartbeatInterval) Send(now, Heartbeat{}, sink);
  WakeAt(last_sent_ + kHeartbeatInterval);
}

template <class Sink>
void HotPath::Close(Sink& sink) {
  is_closing_ = true;
  sink.CloseConnection();
}

template <class Message, class Sink>
void HotPath::Send(TimeNs now, Message message, Sink& sink) {
  message.header =
      HeaderFor<Message>(next_seq_, static_cast<std::uint64_t>(now));
  sink.Send(AsBytes(message));
  sink.SendNow();
  if constexpr (std::is_same_v<Message, Logon> ||
                std::is_same_v<Message, Heartbeat>) {
    ++next_seq_;
    last_sent_ = now;
  } else {
    NoteRequest(now, Message::kType, sink);
  }
}

template <class Sink>
void HotPath::NoteRequest(TimeNs now, MessageType type, Sink& sink) {
  budget_.OnSend(now);
  Write(now,
        RequestSent{.packet = feed_.next_seq() - 1,
                    .seq = next_seq_,
                    .available = budget_.Available(now),
                    .message_type = static_cast<std::uint8_t>(type)},
        sink);
  ++next_seq_;
  last_sent_ = now;
}

}  // namespace strikeline

#endif  // STRIKELINE_MAKER_HOT_PATH_H_
