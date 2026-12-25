#ifndef STRIKELINE_EXCHANGE_EXCHANGE_SINK_H_
#define STRIKELINE_EXCHANGE_EXCHANGE_SINK_H_

#include <cstddef>
#include <cstdint>
#include <span>

#include "base/types.h"
#include "exchange/exchange_config.h"

namespace strikeline {

enum class FeedStream : std::uint8_t { kLineA, kLineB, kSnapshot };

// What the exchange does to the outside world: the simulator and the live
// server implement it. Calls come in the order in which the bytes must leave.
// An implementation must not call the exchange.
class ExchangeSink {
 public:
  ExchangeSink() = default;
  ExchangeSink(const ExchangeSink&) = delete;
  ExchangeSink& operator=(const ExchangeSink&) = delete;
  virtual ~ExchangeSink() = default;

  // Returns how many of the bytes the connection has taken. The exchange offers
  // the rest again with each later request, and in Exchange::OnWritable.
  virtual std::size_t Send(ConnectionId connection,
                           std::span<const std::byte> bytes) = 0;
  // The exchange ends the connection. The number is free for another one when
  // the running call has returned.
  virtual void Close(ConnectionId connection) = 0;
  virtual void SendPacket(Product channel, FeedStream stream,
                          std::span<const std::byte> packet) = 0;
};

}  // namespace strikeline

#endif  // STRIKELINE_EXCHANGE_EXCHANGE_SINK_H_
