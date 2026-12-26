#ifndef STRIKELINE_LIVE_LIVE_CONFIG_H_
#define STRIKELINE_LIVE_LIVE_CONFIG_H_

#include <cstdint>
#include <string>

#include "base/config.h"
#include "base/time.h"
#include "base/types.h"
#include "protocol/feed_messages.h"

namespace strikeline {

// The section [live] of a configuration file, for both processes. Addresses are
// IPv4.
struct LiveConfig {
  // The local address of the network interface for the feed.
  std::string interface;
  // Multicast or unicast. The six streams use consecutive ports: line A, line B
  // and the snapshots of the future, then those of the options.
  std::string feed_address;
  std::int64_t feed_port = 0;
  // The exchange waits here for connections.
  std::string order_address;
  std::int64_t order_port = 0;

  // The processors that the threads are bound to: all different, or all -1,
  // which means any.
  std::int64_t cpu_hot = -1;
  std::int64_t cpu_fit = -1;
  std::int64_t cpu_record = -1;
  std::int64_t cpu_world = -1;
  // How the hot path receives the future's feed: through the kernel's sockets
  // or through AF_XDP. The options' feed always comes through sockets.
  std::string receiver = "kernel";
  // For AF_XDP: who moves a packet into the memory of the market maker, the
  // kernel ("copy") or the network card ("zerocopy"). "auto" prefers the card.
  std::string bind_mode = "auto";
  // How long the kernel polls the network card when a socket is read.
  TimeNs busy_poll = 0;

  std::string journal;
  std::string wire_log;    // of the market maker's hot path
  std::string fit_log;     // the wire log of its fit path
  std::string state_file;  // what the exchange keeps for its next process
};

// `live` must outlive `config`.
void AddLiveKeys(Config& config, LiveConfig& live);
// What the ranges of the single keys do not cover. Returns the first error, or
// an empty string.
[[nodiscard]] std::string CheckLiveConfig(const LiveConfig& live);

[[nodiscard]] constexpr std::uint16_t PortOf(const LiveConfig& live,
                                             Product channel,
                                             FeedStream stream) {
  const int first = channel == Product::kFuture ? 0 : kFeedStreamCount;
  return static_cast<std::uint16_t>(live.feed_port + first +
                                    static_cast<int>(stream));
}

}  // namespace strikeline

#endif  // STRIKELINE_LIVE_LIVE_CONFIG_H_
