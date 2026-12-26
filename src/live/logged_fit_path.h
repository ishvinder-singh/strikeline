#ifndef STRIKELINE_LIVE_LOGGED_FIT_PATH_H_
#define STRIKELINE_LIVE_LOGGED_FIT_PATH_H_

#include <cstddef>
#include <span>

#include "base/time.h"
#include "journal/records.h"
#include "live/wire_log.h"
#include "maker/fit_path.h"
#include "maker/maker_config.h"
#include "maker/path_messages.h"
#include "pricing/contracts.h"
#include "protocol/feed_messages.h"

namespace strikeline {

// A fit path whose input and output go into a wire log. The events are those of
// FitPath.
class LoggedFitPath {
 public:
  LoggedFitPath(const MakerConfig& config, const ExchangeRules& rules,
                const Contracts& contracts, TimeNs now, WireLog& log)
      : log_(log), fit_path_(config, rules, contracts, now) {
    log_.Write(now, WireKind::kStart);
  }

  template <class Sink>
  void OnFeedPacket(TimeNs now, FeedStream stream,
                    std::span<const std::byte> packet, Sink& sink) {
    log_.Write(now, WireKind::kFeedPacket, packet, stream);
    LoggingSink<Sink> logging(now, log_, sink);
    fit_path_.OnFeedPacket(now, stream, packet, logging);
  }
  void OnOwnOrders(TimeNs now, const OwnOrders& orders) {
    log_.Write(now, WireKind::kOwnOrders, std::as_bytes(std::span(&orders, 1)));
    fit_path_.OnOwnOrders(orders);
  }
  void SetOwnOrdersMissing(TimeNs now, bool are_missing) {
    if (are_missing == fit_path_.own_orders_missing()) return;
    log_.Write(now, are_missing ? WireKind::kOwnOrdersMissing
                                : WireKind::kOwnOrdersComplete);
    fit_path_.SetOwnOrdersMissing(now, are_missing);
  }
  template <class Sink>
  void OnTimer(TimeNs now, Sink& sink) {
    log_.Write(now, WireKind::kTimer);
    LoggingSink<Sink> logging(now, log_, sink);
    fit_path_.OnTimer(now, logging);
  }

  [[nodiscard]] const FitPath& fit_path() const { return fit_path_; }

 private:
  template <class Sink>
  class LoggingSink {
   public:
    LoggingSink(TimeNs now, WireLog& log, Sink& sink)
        : now_(now), log_(log), sink_(sink) {}

    void SendSurface(const SurfaceUpdate& update) {
      log_.Write(now_, WireKind::kSurfaceSent,
                 std::as_bytes(std::span(&update, 1)));
      sink_.SendSurface(update);
    }
    void Journal(const Record& record) { sink_.Journal(record); }

   private:
    TimeNs now_;
    WireLog& log_;
    Sink& sink_;
  };

  WireLog& log_;
  FitPath fit_path_;
};

}  // namespace strikeline

#endif  // STRIKELINE_LIVE_LOGGED_FIT_PATH_H_
