#include "sim/invariants.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include "base/fixed_queue.h"
#include "base/time.h"
#include "base/types.h"
#include "exchange/exchange.h"
#include "exchange/exchange_config.h"
#include "journal/records.h"
#include "protocol/feed_decoder.h"
#include "protocol/feed_messages.h"
#include "protocol/order_messages.h"
#include "protocol/wire.h"
#include "sim/sim_client.h"

namespace strikeline {
namespace {

constexpr std::size_t IndexOf(Product channel) {
  return channel == Product::kFuture ? 0 : 1;
}

// Whether the exchange must have counted a request against the message limit.
bool CountsAgainstLimit(const RequestHandled& request) {
  const auto type = MessageType{request.message_type};
  const auto reason = RejectReason{request.reject_reason};
  if (type == MessageType::kLogon) return false;
  if (type == MessageType::kHeartbeat && request.reject_reason == 0)
    return false;
  return reason != RejectReason::kThrottled &&
         reason != RejectReason::kSequence;
}

}  // namespace

Invariants::Invariants(const ExchangeConfig& config, BookOracle* oracle,
                       std::uint64_t comparison_interval)
    : oracle_(oracle),
      comparison_interval_(comparison_interval),
      throttle_window_(config.throttle_window) {
  accepted_.reserve(config.participants.size());
  for (const ParticipantConfig& participant : config.participants)
    accepted_.emplace_back(participant.message_limit);
}

void Invariants::OnRecord(const Record& record) {
  switch (record.type) {
    case RecordType::kRequest:
      OnRequest(record.time, BodyOf<RequestHandled>(record));
      break;
    case RecordType::kMatch:
      unpublished_.push_back(BodyOf<MatchMade>(record));
      break;
    case RecordType::kEpochStarted:
      for (FixedQueue<TimeNs>& times : accepted_) times.clear();
      break;
    default:
      break;
  }
}

// With a limit of n, the n requests before an accepted one cannot all be
// younger than the window.
void Invariants::OnRequest(TimeNs now, const RequestHandled& request) {
  ++requests_;
  FixedQueue<TimeNs>& times = accepted_.at(request.participant);
  if (times.capacity() == 0 || !CountsAgainstLimit(request)) return;
  if (times.full()) {
    if (now - times.front() < throttle_window_) {
      Fail("message_limit", now,
           "participant " + std::to_string(request.participant) + " had " +
               std::to_string(times.size() + 1) +
               " requests accepted within the window");
    }
    times.pop_front();
  }
  times.push_back(now);
}

void Invariants::OnIncrementalPacket(TimeNs now, Product channel,
                                     std::span<const std::byte> packet,
                                     const Exchange& exchange) {
  ForEachMessage(packet, [&]<class Message>(const Message& message) {
    if constexpr (std::is_same_v<Message, OrderExecute>) OnTrade(now, message);
  });
  const auto header = Load<PacketHeader>(packet);
  Channel& c = channels_[IndexOf(channel)];
  c.last_sent = {.epoch = header.epoch, .seq = header.seq};
  if ((header.flags & kLastPacket) == 0) return;
  c.expected.push_back(
      {.packet = c.last_sent, .digest = exchange.book(channel).Digest()});
}

void Invariants::OnTrade(TimeNs now, const OrderExecute& trade) {
  const MatchMade match =
      unpublished_.empty() ? MatchMade{} : unpublished_.front();
  if (match.trade_id != trade.trade_id || match.price != trade.price ||
      match.qty != trade.qty || match.instrument != trade.instrument ||
      match.incoming_side == trade.side) {
    Fail("trades", now,
         "trade " + std::to_string(trade.trade_id) +
             " of the feed is not the next one in the exchange's records");
  }
  if (!unpublished_.empty()) unpublished_.pop_front();
}

void Invariants::OnClientRestart() {
  for (Channel& channel : channels_) channel.newest = {};
}

void Invariants::OnDelivery(Product channel, const PacketHeader& header) {
  PacketId& newest = channels_[IndexOf(channel)].newest;
  // The number of a snapshot packet counts something else.
  const bool counts = header.kind != PacketKind::kSnapshot;
  newest = std::max(
      newest, PacketId{.epoch = header.epoch, .seq = counts ? header.seq : 0});
}

void Invariants::OnClientBook(TimeNs now, Product channel,
                              const SimClient::Belief& belief) {
  Channel& c = channels_[IndexOf(channel)];
  const auto describe = [channel](const PacketId& packet) {
    return "packet " + std::to_string(packet.seq) + " of epoch " +
           std::to_string(packet.epoch) + " of channel " +
           std::to_string(static_cast<int>(channel));
  };
  if (belief.last_packet < c.newest) {
    Fail("client_sync", now,
         "the client calls its book complete after " +
             describe(belief.last_packet) + ", but has heard of " +
             describe(c.newest));
  }
  // A new epoch can begin with a heartbeat instead of a packet.
  if (belief.last_packet > std::max(c.newest, c.last_sent)) {
    Fail("client_sync", now,
         "the client calls its book complete after " +
             describe(belief.last_packet) + ", which nobody has sent");
  }
  while (!c.expected.empty() && c.expected.front().packet < belief.last_packet)
    c.expected.pop_front();
  if (c.expected.empty() || c.expected.front().packet != belief.last_packet)
    return;
  ++digests_checked_;
  if (belief.book->Digest() != c.expected.front().digest) {
    Fail("client_book", now,
         "the client's book differs from the exchange's after " +
             describe(belief.last_packet));
  }
  c.expected.pop_front();
}

void Invariants::OnRecoveryTime(TimeNs now, const SimClient& client) {
  for (const Product channel : {Product::kFuture, Product::kOptions}) {
    if (!client.BeliefAbout(channel)) {
      Fail("recovery", now,
           "the client has no complete book of channel " +
               std::to_string(static_cast<int>(channel)));
    }
  }
}

void Invariants::OnExchangeIdle(TimeNs now, const Exchange& exchange) {
  if (!unpublished_.empty()) {
    Fail("trades", now,
         "trade " + std::to_string(unpublished_.front().trade_id) +
             " is not on the feed");
  }
  if (requests_ - compared_at_ >= comparison_interval_)
    CompareBooks(now, exchange);
}

void Invariants::CompareBooks(TimeNs now, const Exchange& exchange) {
  compared_at_ = requests_;
  if (oracle_ == nullptr) return;
  std::string difference = oracle_->Compare(exchange);
  if (!difference.empty()) Fail("exchange_book", now, std::move(difference));
}

void Invariants::OnEnd(TimeNs now, const Exchange& exchange) {
  if (!violation_) CompareBooks(now, exchange);
}

void Invariants::Fail(std::string invariant, TimeNs now, std::string what) {
  if (violation_) return;
  violation_ = {
      .invariant = std::move(invariant), .time = now, .what = std::move(what)};
}

}  // namespace strikeline
