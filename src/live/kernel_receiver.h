#ifndef STRIKELINE_LIVE_KERNEL_RECEIVER_H_
#define STRIKELINE_LIVE_KERNEL_RECEIVER_H_

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "base/types.h"
#include "journal/records.h"
#include "live/live_config.h"
#include "live/socket.h"
#include "protocol/feed_messages.h"

namespace strikeline {

// Receives the three streams of one channel through the kernel's sockets.
class KernelReceiver {
 public:
  KernelReceiver(const LiveConfig& live, Product channel) {
    for (std::size_t i = 0; i < kFeedStreamCount; ++i) {
      const std::uint16_t port =
          PortOf(live, channel, static_cast<FeedStream>(i));
      sockets_.emplace_back(
          live.interface, MakeAddress(live.feed_address, port), live.busy_poll);
    }
  }

  // Calls handler(stream, packet) for at most one packet of each stream.
  // Returns their number.
  template <class Handler>
  int Poll(Handler&& handler) {
    int packets = 0;
    for (std::size_t i = 0; i < sockets_.size(); ++i) {
      const auto packet = sockets_[i].Receive();
      if (!packet) continue;
      handler(static_cast<FeedStream>(i), *packet);
      ++packets;
    }
    received_ += static_cast<std::uint64_t>(packets);
    return packets;
  }

  // Packets that the kernel has dropped because a buffer was full.
  [[nodiscard]] std::uint64_t dropped() const {
    std::uint64_t dropped = 0;
    for (const UdpReceiver& socket : sockets_) dropped += socket.dropped();
    return dropped;
  }

  // For people.
  [[nodiscard]] std::string Describe() const {
    return "kernel sockets with buffers of " +
           std::to_string(sockets_[0].buffer_size()) + " bytes";
  }

  // What it has done up to now.
  [[nodiscard]] FeedReceived Finish() const {
    return {
        .receiver = static_cast<std::uint64_t>(ReceiverKind::kKernelSockets),
        .received = received_,
        .dropped = dropped()};
  }

 private:
  std::vector<UdpReceiver> sockets_;
  std::uint64_t received_ = 0;
};

}  // namespace strikeline

#endif  // STRIKELINE_LIVE_KERNEL_RECEIVER_H_
