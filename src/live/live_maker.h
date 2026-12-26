#ifndef STRIKELINE_LIVE_LIVE_MAKER_H_
#define STRIKELINE_LIVE_LIVE_MAKER_H_

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>

#include "base/time.h"
#include "journal/records.h"
#include "live/clock.h"
#include "live/live_config.h"
#include "live/logged_hot_path.h"
#include "live/path_links.h"
#include "live/reaction_timer.h"
#include "live/recorder.h"
#include "live/socket.h"
#include "live/wire_log.h"
#include "maker/hot_path.h"
#include "maker/maker_config.h"
#include "maker/path_messages.h"
#include "pricing/contracts.h"
#include "pricing/vol_surface.h"
#include "protocol/order_messages.h"
#include "protocol/wire.h"

namespace strikeline {

// The market maker's hot path between real sockets. One thread does everything
// and never waits. `Receiver` brings the feed of the future, see
// KernelReceiver.
template <class Receiver>
class LiveMaker {
 public:
  // Without a surface, the hot path waits for the first one of the fit path.
  LiveMaker(const MakerConfig& config, const ExchangeRules& rules,
            const Contracts& contracts,
            const std::optional<VolSurface>& surface, const LiveConfig& live,
            Receiver& receiver, const Clock& clock, JournalRing& journal,
            WireLog& wire_log, PathLinks& links)
      : clock_(clock),
        journal_(journal),
        receiver_(receiver),
        links_(links),
        connector_(MakeAddress(live.order_address,
                               static_cast<std::uint16_t>(live.order_port))),
        timer_(static_cast<std::uint32_t>(rules.max_quote_entries)),
        hot_path_(config, rules, contracts, clock.Now(), wire_log),
        surface_(surface) {}

  // Trades until the kill switch acts, for a reason of its own or because
  // `stop` has become true, and all quotes are deleted. Returns the reason.
  KillReason Run(const std::atomic<bool>& stop);

  // What the hot path does
  void Send(std::span<const std::byte> message);
  void CloseConnection() { must_close_ = true; }
  bool SendOwnOrders(const OwnOrders& orders) {
    return links_.SendOwnOrders(orders);
  }
  void LoseOwnOrders() { links_.LoseOwnOrders(); }
  void Journal(const Record& record) {
    timer_.OnRecord(record,
                    ReactionTimer::WantsTimeOf(record) ? clock_.Now() : 0);
    journal_.Write(record);
  }

 private:
  // So often in a row, up to three packets each time. The exchange's answers
  // may have to wait for that.
  static constexpr int kMaxPolls = 10;
  static constexpr TimeNs kConnectInterval = 100 * kMillisecond;
  // An attempt without an answer. After this time, the kernel would send its
  // first packet again, and then wait longer each time.
  static constexpr TimeNs kAnswerLimit = kSecond;

  void ReceiveFeed();
  void ReceiveOrderBytes();
  void ReceiveSurface();
  void KeepConnected(TimeNs now);
  void SendCollected();
  // The hot path may not be called while it is running. So whatever happens to
  // the connection meanwhile takes effect afterwards.
  void FinishEvent(TimeNs now);

  const Clock& clock_;
  JournalRing& journal_;
  Receiver& receiver_;
  PathLinks& links_;
  TcpConnector connector_;
  TcpConnection connection_;
  bool must_close_ = false;
  TimeNs last_attempt_ = 0;
  ReactionTimer timer_;
  std::array<std::byte, 4'096> buffer_{};
  // The first message of an event leaves at once, because it replaces the
  // quotes that lose the most. The others wait here, because one system call
  // for all of them takes less time than one for each.
  std::array<std::byte, 32 * kMaxMessageBytes> outgoing_{};
  std::size_t outgoing_size_ = 0;
  bool has_sent_ = false;  // in this event
  LoggedHotPath hot_path_;
  std::optional<VolSurface> surface_;
};

// Implementation details below.

template <class Receiver>
KillReason LiveMaker<Receiver>::Run(const std::atomic<bool>& stop) {
  const HotPath& hot_path = hot_path_.hot_path();
  if (surface_)
    hot_path_.OnSurface(clock_.Now(), {.surface = *surface_}, *this);
  while (true) {
    ReceiveFeed();
    ReceiveOrderBytes();
    ReceiveSurface();
    const TimeNs now = clock_.Now();
    if (hot_path.NextTimer() <= now) {
      hot_path_.OnTimer(now, *this);
      FinishEvent(now);
    }
    const std::optional<KillReason> reason = hot_path.kill_reason();
    if (!reason) {
      KeepConnected(now);
      if (stop.load(std::memory_order_relaxed)) {
        hot_path_.OnKill(now, *this);
        FinishEvent(now);
      }
      continue;
    }
    // Without an answer, the hot path soon ends the connection.
    if (hot_path.is_deleted_for_good() || !connection_.is_open()) {
      connection_.Close();
      return *reason;
    }
  }
}

template <class Receiver>
void LiveMaker<Receiver>::ReceiveFeed() {
  for (int polls = 0; polls < kMaxPolls; ++polls) {
    const int received = receiver_.Poll(
        [this](FeedStream stream, std::span<const std::byte> packet) {
          const TimeNs now = clock_.Now();
          timer_.OnPacket(now);
          hot_path_.OnFeedPacket(now, stream, packet, *this);
          SendCollected();
          if (const auto timing = timer_.Finish())
            journal_.Write(MakeRecord(now, Actor::kHotPath, *timing));
          FinishEvent(now);
        });
    if (received == 0) return;
  }
}

template <class Receiver>
void LiveMaker<Receiver>::ReceiveOrderBytes() {
  if (!connection_.is_open()) return;
  const auto [status, bytes] = connection_.Receive(buffer_);
  if (status == TcpConnection::Status::kNothing) return;
  const TimeNs now = clock_.Now();
  if (status == TcpConnection::Status::kBytes) {
    hot_path_.OnOrderBytes(now, bytes, *this);
  } else {
    must_close_ = true;
  }
  FinishEvent(now);
}

template <class Receiver>
void LiveMaker<Receiver>::ReceiveSurface() {
  const std::optional<SurfaceUpdate> update = links_.TakeSurface();
  if (!update) return;
  const TimeNs now = clock_.Now();
  hot_path_.OnSurface(now, *update, *this);
  FinishEvent(now);
}

template <class Receiver>
void LiveMaker<Receiver>::KeepConnected(TimeNs now) {
  if (connection_.is_open()) return;
  const TcpConnector::Result result = connector_.Poll();
  if (result != TcpConnector::Result::kConnected) {
    const bool is_waiting = result == TcpConnector::Result::kWaiting;
    if (now - last_attempt_ < (is_waiting ? kAnswerLimit : kConnectInterval))
      return;
    last_attempt_ = now;
    connector_.Start();
    return;
  }
  connection_ = connector_.Take();
  hot_path_.OnConnected(now, *this);
  FinishEvent(now);
}

template <class Receiver>
void LiveMaker<Receiver>::FinishEvent(TimeNs now) {
  SendCollected();
  while (must_close_) {
    must_close_ = false;
    connection_.Close();
    hot_path_.OnDisconnected(now, *this);
    SendCollected();
  }
  has_sent_ = false;
}

template <class Receiver>
void LiveMaker<Receiver>::Send(std::span<const std::byte> message) {
  if (must_close_) return;
  if (message.size() > outgoing_.size() - outgoing_size_) SendCollected();
  std::memcpy(outgoing_.data() + outgoing_size_, message.data(),
              message.size());
  outgoing_size_ += message.size();
  timer_.OnMessage(Load<MessageHeader>(message).seq);
  if (!has_sent_) SendCollected();
}

template <class Receiver>
void LiveMaker<Receiver>::SendCollected() {
  if (outgoing_size_ == 0) return;
  const auto bytes =
      std::span<const std::byte>(outgoing_).first(outgoing_size_);
  outgoing_size_ = 0;
  has_sent_ = true;
  // Without the rest of a message, the exchange could not read the next one.
  if (connection_.Send(bytes) != bytes.size()) must_close_ = true;
  if (timer_.WantsTimeOfCall()) timer_.OnSent(clock_.Now());
}

}  // namespace strikeline

#endif  // STRIKELINE_LIVE_LIVE_MAKER_H_
