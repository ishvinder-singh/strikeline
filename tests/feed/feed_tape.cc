#include "tests/feed/feed_tape.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>
#include <vector>

#include "base/types.h"
#include "exchange/exchange_config.h"
#include "gtest/gtest.h"
#include "journal/records.h"
#include "protocol/feed_messages.h"
#include "protocol/order_messages.h"
#include "protocol/wire.h"
#include "tests/exchange/test_market.h"

namespace strikeline {
namespace {

// The tape decides when snapshots are taken.
ExchangeConfig WithoutSnapshots(ExchangeConfig config) {
  config.snapshot_interval_future = 0;
  config.snapshot_interval_options = 0;
  return config;
}

}  // namespace

FeedTape::FeedTape(const ExchangeConfig& config, Product channel)
    : channel_(channel), exchange_(WithoutSnapshots(config), now_) {}

std::vector<Bytes> FeedTape::MoveFuture(std::int32_t value) {
  exchange_.OnFutureMove(now_, Price(value), *this);
  return Take();
}

std::vector<Bytes> FeedTape::EnterQuotes(
    const std::vector<QuoteEntry>& entries) {
  exchange_.OnQuotes(now_, kQuoter, entries, *this);
  return Take();
}

std::vector<Bytes> FeedTape::EnterOrder(const NewOrder& order) {
  exchange_.OnOrder(now_, kFutureMaker, order, *this);
  return Take();
}

std::vector<Bytes> FeedTape::Heartbeat() {
  // Both channels beat, in an order that does not matter here.
  while (packets_.empty()) {
    now_ = exchange_.NextTimer();
    exchange_.OnTimer(now_, *this);
  }
  return Take();
}

std::vector<Bytes> FeedTape::Snapshot() {
  exchange_.SendSnapshot(now_, channel_, *this);
  return Take();
}

void FeedTape::Restart() { exchange_.Restart(now_, *this); }

std::size_t FeedTape::Send(ConnectionId /*connection*/,
                           std::span<const std::byte> bytes) {
  return bytes.size();
}

void FeedTape::Close(ConnectionId /*connection*/) {}

void FeedTape::SendPacket(Product channel, FeedStream stream,
                          std::span<const std::byte> packet) {
  if (channel != channel_ || stream == FeedStream::kLineB) return;
  packets_.emplace_back(packet.begin(), packet.end());
  const auto header = Load<PacketHeader>(packet);
  if (header.kind == PacketKind::kIncremental &&
      (header.flags & kLastPacket) != 0) {
    digests_[{header.epoch, header.seq}] = digest();
  }
}

void FeedTape::Journal(const Record& /*record*/) {}

std::vector<Bytes> FeedTape::Take() { return std::exchange(packets_, {}); }

}  // namespace strikeline
