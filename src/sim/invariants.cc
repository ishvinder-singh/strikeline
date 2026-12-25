#include "sim/invariants.h"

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

// More packets than can be on their way: a client is at most this far behind.
constexpr std::size_t kExpectedDigests = 4'096;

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
  for (std::vector<Expected>& ring : expected_) ring.resize(kExpectedDigests);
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
      matched_qty_ += BodyOf<MatchMade>(record).qty;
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

void Invariants::OnIncrementalPacket(Product channel,
                                     std::span<const std::byte> packet,
                                     const Exchange& exchange) {
  ForEachMessage(packet, [this]<class Message>(const Message& message) {
    if constexpr (std::is_same_v<Message, OrderExecute>)
      executed_qty_ += message.qty;
  });
  const auto header = Load<PacketHeader>(packet);
  if ((header.flags & kLastPacket) == 0) return;
  expected_[IndexOf(channel)][header.seq % kExpectedDigests] = {
      .epoch = header.epoch,
      .seq = header.seq,
      .digest = exchange.book(channel).Digest()};
}

void Invariants::OnClientBook(TimeNs now, Product channel,
                              const SimClient::Belief& belief) {
  Expected& expected =
      expected_[IndexOf(channel)][belief.last_packet % kExpectedDigests];
  if (expected.checked || expected.seq != belief.last_packet ||
      expected.epoch != belief.epoch) {
    return;
  }
  expected.checked = true;
  ++digests_checked_;
  if (belief.book->Digest() == expected.digest) return;
  Fail("client_book", now,
       "the client's book of channel " +
           std::to_string(static_cast<int>(channel)) +
           " differs from the exchange's after packet " +
           std::to_string(belief.last_packet) + " of epoch " +
           std::to_string(belief.epoch));
}

void Invariants::OnExchangeIdle(TimeNs now, const Exchange& exchange) {
  // That buyers and sellers traded the same needs no check, because one
  // record stands for both.
  if (matched_qty_ != executed_qty_) {
    Fail("volume", now,
         "the exchange matched " + std::to_string(matched_qty_) +
             " contracts, but the feed shows " + std::to_string(executed_qty_));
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
