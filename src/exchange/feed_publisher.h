#ifndef STRIKELINE_EXCHANGE_FEED_PUBLISHER_H_
#define STRIKELINE_EXCHANGE_FEED_PUBLISHER_H_

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "base/time.h"
#include "base/types.h"
#include "book/order_book.h"
#include "exchange/exchange_sink.h"
#include "protocol/feed_messages.h"
#include "protocol/wire.h"

namespace strikeline {

// Writes the feed of one channel. The caller adds the messages of one
// transaction and then publishes them together.
class FeedPublisher {
 public:
  // A snapshot interval of 0 switches regular snapshots off.
  FeedPublisher(Product channel, TimeNs heartbeat_interval,
                TimeNs snapshot_interval);

  void Restart(TimeNs now, std::uint16_t epoch);

  template <class Message>
  void Add(const Message& message) {
    const auto bytes = AsBytes(message);
    pending_.insert(pending_.end(), bytes.begin(), bytes.end());
  }

  // Sends the added messages as one transaction. Does nothing without any.
  void Publish(TimeNs now, ExchangeSink& sink);
  void SendHeartbeat(TimeNs now, ExchangeSink& sink);
  // Sends a whole cycle. No transaction may be open.
  void SendSnapshot(TimeNs now, const OrderBook& book, ExchangeSink& sink);

  // The number of the last incremental packet.
  [[nodiscard]] std::uint64_t seq() const { return seq_; }
  [[nodiscard]] TimeNs next_heartbeat() const { return next_heartbeat_; }
  [[nodiscard]] TimeNs next_snapshot() const { return next_snapshot_; }

 private:
  void SendPending(TimeNs now, PacketKind kind, std::uint64_t& seq,
                   ExchangeSink& sink);
  void SendPacket(PacketKind kind, std::span<const std::byte> packet,
                  ExchangeSink& sink) const;

  Product channel_;
  TimeNs heartbeat_interval_;
  TimeNs snapshot_interval_;
  std::uint16_t epoch_ = 0;
  std::uint64_t seq_ = 0;
  std::uint64_t snapshot_seq_ = 0;  // of the last snapshot packet
  std::uint64_t cycle_ = 0;
  TimeNs next_heartbeat_ = kNever;
  TimeNs next_snapshot_ = kNever;
  std::vector<std::byte> pending_;
};

}  // namespace strikeline

#endif  // STRIKELINE_EXCHANGE_FEED_PUBLISHER_H_
