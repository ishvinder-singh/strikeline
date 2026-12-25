#ifndef STRIKELINE_SIM_NETWORK_H_
#define STRIKELINE_SIM_NETWORK_H_

#include <array>
#include <cstddef>
#include <cstdint>

#include "base/random.h"
#include "base/time.h"
#include "base/types.h"
#include "protocol/feed_messages.h"
#include "sim/faults.h"
#include "sim/sim_config.h"

namespace strikeline {

// Decides when messages arrive, and which packets never do.
class Network {
 public:
  explicit Network(const SimConfig& config);

  // The effects of a fault on packets and on the delay of TCP.
  void Begin(const Fault& fault);

  struct Delivery {
    int copies = 0;  // 0: lost
    TimeNs time = 0;
  };
  Delivery SendPacket(TimeNs now, Product channel, FeedStream stream,
                      PacketKind kind);
  // When a fault last lost a packet, or made one arrive late or again, or let
  // the connection stall.
  [[nodiscard]] TimeNs last_harm() const { return last_harm_; }

  // Return the time of arrival.
  TimeNs SendToExchange(TimeNs now) { return to_exchange_.Arrival(now); }
  TimeNs SendToClient(TimeNs now) { return to_client_.Arrival(now); }

 private:
  // One direction of a connection. It keeps the order: nothing arrives before
  // what was sent earlier.
  struct Link {
    TimeNs delay = 0;
    TimeNs mean_jitter = 0;
    Random jitter{0, 0, 0};
    TimeNs last_arrival = 0;
    TimeNs stalled_until = 0;

    TimeNs Arrival(TimeNs now);
  };
  // The faults of one stream of packets. Those named "next" wait for the next
  // packet that changes the book.
  struct Loss {
    std::int64_t next_lost = 0;
    std::int64_t next_copies = 0;
    TimeNs next_delay = 0;
    std::int64_t lost = 0;  // so many of the packets that follow
    TimeNs dead_until = 0;
  };

  static constexpr std::size_t kChannels = 2;
  static std::size_t IndexOf(Product channel, FeedStream stream) {
    return (channel == Product::kFuture ? 0 : kFeedStreamCount) +
           static_cast<std::size_t>(stream);
  }

  std::array<Link, kChannels * kFeedStreamCount> streams_;
  std::array<Loss, kChannels * kFeedStreamCount> losses_;
  TimeNs last_harm_ = 0;
  Link to_exchange_;
  Link to_client_;
};

}  // namespace strikeline

#endif  // STRIKELINE_SIM_NETWORK_H_
