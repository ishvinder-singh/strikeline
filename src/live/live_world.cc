#include "live/live_world.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>

#include "base/time.h"
#include "base/types.h"
#include "exchange/exchange.h"
#include "exchange/exchange_config.h"
#include "journal/records.h"
#include "live/clock.h"
#include "live/live_config.h"
#include "live/recorder.h"
#include "live/socket.h"
#include "live/state_file.h"
#include "protocol/feed_messages.h"
#include "protocol/wire.h"
#include "world/script.h"
#include "world/world.h"
#include "world/world_config.h"

namespace strikeline {

LiveWorld::LiveWorld(const WorldConfig& config, WorldScript script,
                     const LiveConfig& live, ExchangeState state,
                     const Clock& clock, JournalRing& journal)
    : duration_(config.duration),
      clock_(clock),
      journal_(journal),
      world_(config, std::move(script), 0),
      state_file_(live.state_file, static_cast<std::uint16_t>(state.epoch + 1)),
      listener_(MakeAddress(live.order_address,
                            static_cast<std::uint16_t>(live.order_port))) {
  state_file_.SkipFills(state.kept.fills.size());
  if (state.epoch > 0) {
    world_.exchange().Resume(0, static_cast<std::uint16_t>(state.epoch + 1),
                             kMaker, std::move(state.kept));
  }
  for (const Product channel : {Product::kFuture, Product::kOptions}) {
    for (std::size_t stream = 0; stream < kFeedStreamCount; ++stream) {
      const std::uint16_t port =
          PortOf(live, channel, static_cast<FeedStream>(stream));
      senders_.emplace_back(live.interface,
                            MakeAddress(live.feed_address, port));
    }
  }
}

void LiveWorld::Run(const std::atomic<bool>& stop) {
  now_ = due_ = clock_.Now();
  world_.Start(now_, *this);
  while (now_ < duration_ && !stop.load(std::memory_order_relaxed)) {
    DoDueWork();
    AcceptConnection();
    for (ConnectionId id = 0; id < connections_.size(); ++id)
      ServeConnection(id);
    now_ = clock_.Now();
  }
  state_file_.Save(world_.exchange().kept(kMaker));
}

void LiveWorld::DoDueWork() {
  Exchange& exchange = world_.exchange();
  if (exchange.NextRelease() <= now_) {
    due_ = exchange.NextRelease();
    exchange.ReleaseDeferred(now_, *this);
  }
  if (world_.NextTimer() <= now_) {
    due_ = world_.NextTimer();
    world_.OnTimer(now_, *this);
  }
  if (exchange.NextTimer() <= now_) {
    due_ = exchange.NextTimer();
    exchange.OnTimer(now_, *this);
  }
}

// Asking costs a system call, so it does not happen each time.
void LiveWorld::AcceptConnection() {
  if (now_ < next_accept_) return;
  next_accept_ = now_ + kMillisecond;
  for (ConnectionId id = 0; id < connections_.size(); ++id) {
    if (connections_[id].socket.is_open()) continue;
    if (auto socket = listener_.Accept()) {
      connections_[id] = {.socket = *std::move(socket)};
      world_.exchange().OnConnected(now_, id);
    }
    return;
  }
}

void LiveWorld::ServeConnection(ConnectionId id) {
  Connection& connection = connections_[id];
  if (!connection.socket.is_open()) return;
  Exchange& exchange = world_.exchange();
  if (connection.has_more) {
    connection.has_more = false;
    exchange.OnWritable(id, *this);
    if (!connection.socket.is_open()) return;
  }
  const auto [status, bytes] = connection.socket.Receive(buffer_);
  if (status == TcpConnection::Status::kNothing) return;
  now_ = due_ = clock_.Now();
  if (status == TcpConnection::Status::kBytes) {
    exchange.OnBytes(now_, id, bytes, *this);
  } else {
    exchange.OnDisconnected(now_, id, *this);
    connection.socket.Close();
  }
}

std::size_t LiveWorld::Send(ConnectionId connection,
                            std::span<const std::byte> bytes) {
  // A fill must be in the file before anyone can know about it.
  state_file_.SaveFills(world_.exchange().kept(kMaker));
  Connection& target = connections_[connection];
  const std::size_t sent = target.socket.Send(bytes);
  target.has_more = sent < bytes.size();
  return sent;
}

void LiveWorld::Close(ConnectionId connection) {
  connections_[connection].socket.Close();
}

void LiveWorld::SendPacket(Product channel, FeedStream stream,
                           std::span<const std::byte> packet) {
  const auto header = Load<PacketHeader>(packet);
  if (channel == Product::kFuture && stream == FeedStream::kLineA &&
      header.kind == PacketKind::kIncremental) {
    journal_.Write(MakeRecord(
        now_, Actor::kExchange,
        PacketTiming{.seq = header.seq, .due = due_, .sending = clock_.Now()}));
  }
  const std::size_t index =
      (channel == Product::kFuture ? 0 : kFeedStreamCount) +
      static_cast<std::size_t>(stream);
  if (!senders_[index].Send(packet)) ++packets_not_sent_;
}

}  // namespace strikeline
