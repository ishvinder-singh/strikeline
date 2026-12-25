#include "exchange/feed_publisher.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>

#include "base/check.h"
#include "base/time.h"
#include "base/types.h"
#include "book/order_book.h"
#include "exchange/exchange_sink.h"
#include "journal/records.h"
#include "protocol/feed_messages.h"
#include "protocol/wire.h"

namespace strikeline {
namespace {

// One transaction changes each resting order at most once and adds at most two
// orders per option, or three in the future. A snapshot needs less.
constexpr std::size_t kMaxTransactionBytes =
    kMaxRestingOrders * sizeof(OrderExecute) +
    2 * kMaxOptions * sizeof(OrderAdd);

}  // namespace

FeedPublisher::FeedPublisher(Product channel, TimeNs heartbeat_interval,
                             TimeNs snapshot_interval)
    : channel_(channel),
      heartbeat_interval_(heartbeat_interval),
      snapshot_interval_(snapshot_interval) {
  SL_CHECK(heartbeat_interval > 0 && snapshot_interval >= 0);
  pending_.reserve(kMaxTransactionBytes);
}

void FeedPublisher::Restart(TimeNs now, std::uint16_t epoch) {
  pending_.clear();
  epoch_ = epoch;
  seq_ = 0;
  snapshot_seq_ = 0;
  cycle_ = 0;
  next_heartbeat_ = now + heartbeat_interval_;
  next_snapshot_ = snapshot_interval_ > 0 ? now + snapshot_interval_ : kNever;
}

void FeedPublisher::Publish(TimeNs now, ExchangeSink& sink) {
  if (pending_.empty()) return;
  SendPending(now, PacketKind::kIncremental, seq_, sink);
  next_heartbeat_ = now + heartbeat_interval_;
}

void FeedPublisher::SendHeartbeat(TimeNs now, ExchangeSink& sink) {
  const PacketHeader header{.seq = seq_,
                            .send_time_ns = static_cast<std::uint64_t>(now),
                            .epoch = epoch_,
                            .length = sizeof(PacketHeader),
                            .channel = channel_,
                            .kind = PacketKind::kHeartbeat};
  SendPacket(PacketKind::kHeartbeat, AsBytes(header), sink);
  next_heartbeat_ = now + heartbeat_interval_;
}

void FeedPublisher::SendSnapshot(TimeNs now, const OrderBook& book,
                                 ExchangeSink& sink) {
  SL_CHECK(pending_.empty());
  const auto order_count = static_cast<std::uint32_t>(book.order_count());
  ++cycle_;
  Add(SnapshotBegin{
      .order_count = order_count, .last_seq = seq_, .cycle = cycle_});
  book.ForEachOrder([this](const Order& order) {
    Add(OrderAdd{.side = order.side,
                 .instrument = order.instrument,
                 .order_id = order.id,
                 .price = order.price,
                 .qty = order.qty});
  });
  Add(SnapshotEnd{.order_count = order_count,
                  .cycle = cycle_,
                  .book_digest = book.Digest()});
  SendPending(now, PacketKind::kSnapshot, snapshot_seq_, sink);
  if (snapshot_interval_ > 0) next_snapshot_ = now + snapshot_interval_;
}

void FeedPublisher::SendPending(TimeNs now, PacketKind kind, std::uint64_t& seq,
                                ExchangeSink& sink) {
  std::span<const std::byte> rest(pending_);
  while (!rest.empty()) {
    PacketHeader header{.seq = ++seq,
                        .send_time_ns = static_cast<std::uint64_t>(now),
                        .epoch = epoch_,
                        .channel = channel_,
                        .kind = kind};
    // Whole messages, as many as fit.
    std::size_t taken = 0;
    while (taken < rest.size()) {
      const std::size_t size = Load<FeedMessageStart>(rest.subspan(taken)).size;
      if (sizeof(header) + taken + size > kMaxPacketBytes) break;
      taken += size;
      ++header.msg_count;
    }
    header.length = static_cast<std::uint16_t>(sizeof(header) + taken);
    if (taken == rest.size()) header.flags = kLastPacket;
    if (channel_ == Product::kFuture && kind == PacketKind::kIncremental)
      sink.Journal(MakeRecord(now, Actor::kExchange, PacketSent{.seq = seq}));

    std::array<std::byte, kMaxPacketBytes> packet{};
    std::memcpy(packet.data(), &header, sizeof(header));
    std::memcpy(packet.data() + sizeof(header), rest.data(), taken);
    SendPacket(kind, std::span(packet).first(header.length), sink);
    rest = rest.subspan(taken);
  }
  pending_.clear();
}

void FeedPublisher::SendPacket(PacketKind kind,
                               std::span<const std::byte> packet,
                               ExchangeSink& sink) const {
  if (kind == PacketKind::kSnapshot) {
    sink.SendPacket(channel_, FeedStream::kSnapshot, packet);
  } else {
    sink.SendPacket(channel_, FeedStream::kLineA, packet);
    sink.SendPacket(channel_, FeedStream::kLineB, packet);
  }
}

}  // namespace strikeline
