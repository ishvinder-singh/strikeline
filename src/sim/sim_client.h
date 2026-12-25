#ifndef STRIKELINE_SIM_SIM_CLIENT_H_
#define STRIKELINE_SIM_SIM_CLIENT_H_

#include <compare>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

#include "base/time.h"
#include "base/types.h"
#include "book/order_book.h"
#include "journal/records.h"
#include "maker/hot_path.h"
#include "pricing/vol_surface.h"
#include "protocol/feed_messages.h"

namespace strikeline {

// What a client does to the outside world.
class ClientSink {
 public:
  ClientSink() = default;
  ClientSink(const ClientSink&) = delete;
  ClientSink& operator=(const ClientSink&) = delete;
  virtual ~ClientSink() = default;

  // One whole message.
  virtual void Send(std::span<const std::byte> message) = 0;
  virtual void CloseConnection() = 0;
  virtual void Journal(const Record& record) = 0;
};

// Names a packet of one channel that changes its book. Later ones are greater.
struct PacketId {
  std::uint16_t epoch = 0;
  std::uint64_t seq = 0;

  auto operator<=>(const PacketId&) const = default;
};

// The other side of the network: it receives the feed, and may have a
// connection to the exchange.
//
// It handles one event at a time and needs time for that, as the configuration
// says. Events that arrive meanwhile wait, and `now` is the time at which the
// client picks the event up. Only packets of the options' channel do not wait,
// and it must not send anything because of them.
class SimClient {
 public:
  SimClient() = default;
  SimClient(const SimClient&) = delete;
  SimClient& operator=(const SimClient&) = delete;
  virtual ~SimClient() = default;

  virtual void OnFeedPacket(TimeNs now, Product channel, FeedStream stream,
                            std::span<const std::byte> packet,
                            ClientSink& sink) = 0;
  virtual void OnTimer(TimeNs now, ClientSink& sink) = 0;
  [[nodiscard]] virtual TimeNs NextTimer() const = 0;

  // The volatility of all options, if the configuration lets the market maker
  // know the true one: at the start, and after each change.
  virtual void OnSurface(TimeNs /*now*/, const VolSurface& /*surface*/,
                         ClientSink& /*sink*/) {}
  // The process starts again and has lost its memory and its connection.
  virtual void OnRestart(TimeNs now) = 0;

  // A client that returns true gets the calls about the connection. It is asked
  // each time before it is connected.
  [[nodiscard]] virtual bool wants_connection() const { return false; }
  virtual void OnConnected(TimeNs /*now*/, ClientSink& /*sink*/) {}
  virtual void OnOrderBytes(TimeNs /*now*/, std::span<const std::byte> /*b*/,
                            ClientSink& /*sink*/) {}
  virtual void OnDisconnected(TimeNs /*now*/, ClientSink& /*sink*/) {}

  // A book that the client believes to be complete.
  struct Belief {
    PacketId last_packet;
    const OrderBook* book = nullptr;
  };
  [[nodiscard]] virtual std::optional<Belief> BeliefAbout(
      Product channel) const = 0;
  // The client's market maker, if it has one.
  [[nodiscard]] virtual const HotPath* maker() const { return nullptr; }
};

}  // namespace strikeline

#endif  // STRIKELINE_SIM_SIM_CLIENT_H_
