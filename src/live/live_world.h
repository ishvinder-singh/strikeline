#ifndef STRIKELINE_LIVE_LIVE_WORLD_H_
#define STRIKELINE_LIVE_LIVE_WORLD_H_

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "base/time.h"
#include "base/types.h"
#include "exchange/exchange_config.h"
#include "exchange/exchange_sink.h"
#include "journal/records.h"
#include "live/clock.h"
#include "live/live_config.h"
#include "live/recorder.h"
#include "live/socket.h"
#include "live/state_file.h"
#include "protocol/feed_messages.h"
#include "world/script.h"
#include "world/world.h"
#include "world/world_config.h"

namespace strikeline {

// The world as a process: the exchange behind real sockets, and its traders.
// One thread does everything and never waits. Moves and orders of the traders
// follow the clock, whatever the market maker does.
class LiveWorld final : private ExchangeSink {
 public:
  // `state` is what an earlier process has left. Throws std::system_error.
  LiveWorld(const WorldConfig& config, WorldScript script,
            const LiveConfig& live, ExchangeState state, const Clock& clock,
            JournalRing& journal);

  // Returns after the configured duration, or when `stop` becomes true.
  void Run(const std::atomic<bool>& stop);

  // Packets that the kernel did not take.
  [[nodiscard]] std::uint64_t packets_not_sent() const {
    return packets_not_sent_;
  }

 private:
  // ExchangeSink
  std::size_t Send(ConnectionId connection,
                   std::span<const std::byte> bytes) override;
  void Close(ConnectionId connection) override;
  void SendPacket(Product channel, FeedStream stream,
                  std::span<const std::byte> packet) override;
  void Journal(const Record& record) override { journal_.Write(record); }

  void DoDueWork();
  void AcceptConnection();
  void ServeConnection(ConnectionId id);

  TimeNs duration_;
  const Clock& clock_;
  JournalRing& journal_;
  World world_;
  StateFile state_file_;
  std::vector<UdpSender> senders_;  // in the order of their ports
  TcpListener listener_;
  struct Connection {
    TcpConnection socket;
    bool has_more = false;  // the kernel did not take everything
  };
  std::array<Connection, kMaxConnections> connections_;
  std::array<std::byte, 4'096> buffer_{};
  TimeNs next_accept_ = 0;
  TimeNs now_ = 0;  // of the running event
  TimeNs due_ = 0;  // when it should have happened
  std::uint64_t packets_not_sent_ = 0;
};

}  // namespace strikeline

#endif  // STRIKELINE_LIVE_LIVE_WORLD_H_
