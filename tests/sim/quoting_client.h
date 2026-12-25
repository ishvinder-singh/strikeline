#ifndef STRIKELINE_TESTS_SIM_QUOTING_CLIENT_H_
#define STRIKELINE_TESTS_SIM_QUOTING_CLIENT_H_

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "base/random.h"
#include "base/time.h"
#include "base/types.h"
#include "pricing/contracts.h"
#include "pricing/vol_surface.h"
#include "protocol/feed_messages.h"
#include "protocol/order_messages.h"
#include "protocol/stream_decoder.h"
#include "sim/sim_client.h"
#include "sim/sim_config.h"
#include "tests/sim/feed_listener.h"

namespace strikeline {

// A client that sends every kind of request, at random moments and more often
// than it may. It quotes around the values that the future's book implies, so
// that it trades. It records all messages if DumpPacket does.
class QuotingClient final : public FeedListener {
 public:
  explicit QuotingClient(const SimConfig& config);

  [[nodiscard]] bool wants_connection() const override { return true; }
  void OnFeedPacket(TimeNs now, Product channel, FeedStream stream,
                    std::span<const std::byte> packet,
                    ClientSink& sink) override;
  void OnConnected(TimeNs now, ClientSink& sink) override;
  void OnOrderBytes(TimeNs now, std::span<const std::byte> bytes,
                    ClientSink& sink) override;
  void OnDisconnected(TimeNs now, ClientSink& sink) override;
  void OnRestart(TimeNs now) override;

  [[nodiscard]] int connections() const { return connections_; }
  // Connections that ended within a message.
  [[nodiscard]] int cut_messages() const { return cut_messages_; }

 protected:
  void OnBookReady(TimeNs now, Product channel, ClientSink& sink) override;

 private:
  template <class Message>
  void Send(TimeNs now, Message message, ClientSink& sink);
  void SendQuotes(TimeNs now, ClientSink& sink);
  void SendSomething(TimeNs now, ClientSink& sink);
  std::int64_t Pick(std::int64_t low, std::int64_t high) {
    return low + random_.Index(high - low + 1);
  }

  Contracts contracts_;
  VolSurface surface_;
  std::int64_t max_entries_;
  Random random_;
  StreamDecoder decoder_{Sender::kExchange};
  bool logged_on_ = false;
  std::uint32_t next_seq_ = 1;
  std::uint32_t last_fill_seq_ = 0;
  ClientOrderId next_order_id_ = 1;
  Price last_future_ = {};

  int connections_ = 0;
  int cut_messages_ = 0;
  std::size_t pending_bytes_ = 0;  // of a message that is not complete
};

}  // namespace strikeline

#endif  // STRIKELINE_TESTS_SIM_QUOTING_CLIENT_H_
