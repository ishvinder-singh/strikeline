#ifndef STRIKELINE_EXCHANGE_EXCHANGE_SINK_H_
#define STRIKELINE_EXCHANGE_EXCHANGE_SINK_H_

#include <cstddef>
#include <span>

#include "base/types.h"
#include "exchange/exchange_config.h"
#include "journal/records.h"
#include "protocol/feed_messages.h"

namespace strikeline {

// What the exchange does to the outside world: the simulator and the live
// server implement it. Calls come in the order in which the bytes must leave.
// An implementation may only call const functions of the exchange. When it gets
// the last packet of a transaction, the book of that channel is as the packet
// leaves it.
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
  // The records of a request come before its packets.
  virtual void Journal(const Record& record) = 0;
};

}  // namespace strikeline

#endif  // STRIKELINE_EXCHANGE_EXCHANGE_SINK_H_
