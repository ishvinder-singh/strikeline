#include "tests/world/world_runner.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>
#include <vector>

#include "base/time.h"
#include "base/types.h"
#include "exchange/exchange.h"
#include "exchange/exchange_config.h"
#include "journal/records.h"
#include "protocol/feed_messages.h"
#include "protocol/order_messages.h"
#include "protocol/wire.h"
#include "tests/protocol/packet_builder.h"
#include "world/script.h"
#include "world/world_config.h"

namespace strikeline {
namespace {

constexpr ConnectionId kConnection = 0;

}  // namespace

WorldRunner::WorldRunner(const WorldConfig& config, WorldScript script)
    : world_(config, std::move(script), now_) {
  world_.Start(now_, *this);
}

void WorldRunner::RunUntil(TimeNs time) {
  while (std::min(world_.NextTimer(), world_.exchange().NextRelease()) <= time)
    Step();
  now_ = time;
}

TimeNs WorldRunner::Step() {
  Exchange& exchange = world_.exchange();
  const TimeNs release = exchange.NextRelease();
  now_ = std::max(now_, std::min(release, world_.NextTimer()));
  if (release <= now_) {
    exchange.ReleaseDeferred(now_, *this);
  } else {
    world_.OnTimer(now_, *this);
  }
  return now_;
}

void WorldRunner::LogOnMaker() {
  next_seq_ = 1;
  world_.exchange().OnConnected(now_, kConnection);
  SendBytes(AsBytes(Logon{.header = HeaderFor<Logon>(next_seq_++, 0),
                          .participant = kMaker}));
}

void WorldRunner::SendQuotes(const std::vector<QuoteEntry>& entries) {
  std::vector<std::byte> bytes;
  AppendBytes(
      bytes,
      MassQuote{.header = HeaderFor<MassQuote>(
                    next_seq_++, 0,
                    sizeof(MassQuote) + entries.size() * sizeof(QuoteEntry)),
                .entry_count = static_cast<std::uint8_t>(entries.size())});
  for (const QuoteEntry& entry : entries) AppendBytes(bytes, entry);
  SendBytes(bytes);
}

void WorldRunner::SendBytes(std::span<const std::byte> bytes) {
  world_.exchange().OnBytes(now_, kConnection, bytes, *this);
}

std::size_t WorldRunner::Send(ConnectionId /*connection*/,
                              std::span<const std::byte> bytes) {
  return bytes.size();
}

void WorldRunner::Close(ConnectionId /*connection*/) {}

void WorldRunner::SendPacket(Product /*channel*/, FeedStream /*stream*/,
                             std::span<const std::byte> /*packet*/) {}

void WorldRunner::Journal(const Record& record) { records_.push_back(record); }

}  // namespace strikeline
