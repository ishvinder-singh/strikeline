#ifndef STRIKELINE_TESTS_FEED_FEED_TAPE_H_
#define STRIKELINE_TESTS_FEED_FEED_TAPE_H_

#include <cstddef>
#include <cstdint>
#include <map>
#include <span>
#include <utility>
#include <vector>

#include "base/time.h"
#include "base/types.h"
#include "exchange/exchange.h"
#include "exchange/exchange_config.h"
#include "exchange/exchange_sink.h"
#include "journal/records.h"
#include "protocol/feed_messages.h"
#include "protocol/order_messages.h"

namespace strikeline {

using Bytes = std::vector<std::byte>;

// An exchange that keeps the packets of one channel, so that a test can deliver
// them in any order, more than once, or never.
class FeedTape final : public ExchangeSink {
 public:
  FeedTape(const ExchangeConfig& config, Product channel);

  // Each returns the packets that it caused, without their copies on line B.
  std::vector<Bytes> MoveFuture(std::int32_t value);
  std::vector<Bytes> EnterQuotes(const std::vector<QuoteEntry>& entries);
  std::vector<Bytes> EnterOrder(const NewOrder& order);
  std::vector<Bytes> Heartbeat();
  std::vector<Bytes> Snapshot();
  void Restart();

  // What the exchange's book was after a packet that ended a transaction, by
  // epoch and number.
  [[nodiscard]] const std::map<std::pair<std::uint16_t, std::uint64_t>,
                               std::uint64_t>&
  digests() const {
    return digests_;
  }
  [[nodiscard]] std::uint64_t digest() const {
    return exchange_.book(channel_).Digest();
  }

  // ExchangeSink
  std::size_t Send(ConnectionId connection,
                   std::span<const std::byte> bytes) override;
  void Close(ConnectionId connection) override;
  void SendPacket(Product channel, FeedStream stream,
                  std::span<const std::byte> packet) override;
  void Journal(const Record& record) override;

 private:
  std::vector<Bytes> Take();

  Product channel_;
  TimeNs now_ = 0;
  std::vector<Bytes> packets_;
  std::map<std::pair<std::uint16_t, std::uint64_t>, std::uint64_t> digests_;
  Exchange exchange_;
};

}  // namespace strikeline

#endif  // STRIKELINE_TESTS_FEED_FEED_TAPE_H_
