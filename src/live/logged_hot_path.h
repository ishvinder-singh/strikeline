#ifndef STRIKELINE_LIVE_LOGGED_HOT_PATH_H_
#define STRIKELINE_LIVE_LOGGED_HOT_PATH_H_

#include <cstddef>
#include <span>

#include "base/time.h"
#include "journal/records.h"
#include "live/wire_log.h"
#include "maker/hot_path.h"
#include "maker/maker_config.h"
#include "maker/path_messages.h"
#include "pricing/contracts.h"
#include "protocol/feed_messages.h"

namespace strikeline {

// A hot path whose input and output go into a wire log. The events are those of
// HotPath.
class LoggedHotPath {
 public:
  LoggedHotPath(const MakerConfig& config, const ExchangeRules& rules,
                const Contracts& contracts, TimeNs now, WireLog& log)
      : log_(log), hot_path_(config, rules, contracts, now) {
    log_.Write(now, WireKind::kStart);
  }

  template <class Sink>
  void OnFeedPacket(TimeNs now, FeedStream stream,
                    std::span<const std::byte> packet, Sink& sink) {
    log_.Write(now, WireKind::kFeedPacket, packet, stream);
    LoggingSink<Sink> logging(now, log_, sink);
    hot_path_.OnFeedPacket(now, stream, packet, logging);
  }
  template <class Sink>
  void OnOrderBytes(TimeNs now, std::span<const std::byte> bytes, Sink& sink) {
    log_.Write(now, WireKind::kOrderBytes, bytes);
    LoggingSink<Sink> logging(now, log_, sink);
    hot_path_.OnOrderBytes(now, bytes, logging);
  }
  template <class Sink>
  void OnTimer(TimeNs now, Sink& sink) {
    log_.Write(now, WireKind::kTimer);
    LoggingSink<Sink> logging(now, log_, sink);
    hot_path_.OnTimer(now, logging);
  }
  template <class Sink>
  void OnConnected(TimeNs now, Sink& sink) {
    log_.Write(now, WireKind::kConnected);
    LoggingSink<Sink> logging(now, log_, sink);
    hot_path_.OnConnected(now, logging);
  }
  template <class Sink>
  void OnDisconnected(TimeNs now, Sink& sink) {
    log_.Write(now, WireKind::kDisconnected);
    LoggingSink<Sink> logging(now, log_, sink);
    hot_path_.OnDisconnected(now, logging);
  }
  template <class Sink>
  void OnSurface(TimeNs now, const SurfaceUpdate& update, Sink& sink) {
    log_.Write(now, WireKind::kSurface, std::as_bytes(std::span(&update, 1)));
    LoggingSink<Sink> logging(now, log_, sink);
    hot_path_.OnSurface(now, update, logging);
  }
  template <class Sink>
  void OnKill(TimeNs now, Sink& sink) {
    log_.Write(now, WireKind::kKill);
    LoggingSink<Sink> logging(now, log_, sink);
    hot_path_.OnKill(now, logging);
  }

  [[nodiscard]] const HotPath& hot_path() const { return hot_path_; }

 private:
  template <class Sink>
  class LoggingSink {
   public:
    LoggingSink(TimeNs now, WireLog& log, Sink& sink)
        : now_(now), log_(log), sink_(sink) {}

    void Send(std::span<const std::byte> message) {
      log_.Write(now_, WireKind::kMessageSent, message);
      sink_.Send(message);
    }
    void SendNow() { sink_.SendNow(); }
    void CloseConnection() {
      log_.Write(now_, WireKind::kConnectionClosed);
      sink_.CloseConnection();
    }
    bool SendOwnOrders(const OwnOrders& orders) {
      return sink_.SendOwnOrders(orders);
    }
    void LoseOwnOrders() { sink_.LoseOwnOrders(); }
    void Journal(const Record& record) { sink_.Journal(record); }

   private:
    TimeNs now_;
    WireLog& log_;
    Sink& sink_;
  };

  WireLog& log_;
  HotPath hot_path_;
};

}  // namespace strikeline

#endif  // STRIKELINE_LIVE_LOGGED_HOT_PATH_H_
