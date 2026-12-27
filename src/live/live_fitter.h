#ifndef STRIKELINE_LIVE_LIVE_FITTER_H_
#define STRIKELINE_LIVE_LIVE_FITTER_H_

#include <atomic>
#include <chrono>
#include <cstddef>
#include <exception>
#include <span>
#include <thread>

#include "base/time.h"
#include "journal/records.h"
#include "live/clock.h"
#include "live/logged_fit_path.h"
#include "live/path_links.h"
#include "live/recorder.h"
#include "live/wire_log.h"
#include "maker/maker_config.h"
#include "maker/path_messages.h"
#include "pricing/contracts.h"
#include "protocol/feed_messages.h"

namespace strikeline {

// Runs the market maker's fit path in a thread of its own. `Receiver` brings
// the options' feed, see KernelReceiver.
template <class Receiver>
class LiveFitter {
 public:
  // Starts the thread. Nobody else may use the receiver, the journal and the
  // log until Finish() has returned.
  LiveFitter(const MakerConfig& config, const ExchangeRules& rules,
             const Contracts& contracts, Receiver& receiver, const Clock& clock,
             JournalRing& journal, WireLog& wire_log, PathLinks& links)
      : receiver_(receiver),
        clock_(clock),
        journal_(journal),
        links_(links),
        fit_path_(config, rules, contracts, clock.Now(), wire_log),
        thread_([this] { Run(); }) {}
  LiveFitter(const LiveFitter&) = delete;
  LiveFitter& operator=(const LiveFitter&) = delete;
  ~LiveFitter() { Stop(); }

  // Ends the thread. Throws what has gone wrong in it.
  void Finish() {
    Stop();
    if (error_) std::rethrow_exception(error_);
  }

  // What the fit path does
  void SendSurface(const SurfaceUpdate& update) { links_.SendSurface(update); }
  void Journal(const Record& record) { journal_.Write(record); }

 private:
  void Run();
  void Stop() {
    is_stopping_.store(true, std::memory_order_relaxed);
    if (thread_.joinable()) thread_.join();
  }

  Receiver& receiver_;
  const Clock& clock_;
  JournalRing& journal_;
  PathLinks& links_;
  LoggedFitPath fit_path_;
  std::atomic<bool> is_stopping_ = false;
  std::exception_ptr error_;  // read after the thread has ended
  std::thread thread_;        // the last member, because it uses the others
};

// Implementation details below.

template <class Receiver>
void LiveFitter<Receiver>::Run() try {
  // Short against the time that orders need to settle.
  constexpr std::chrono::microseconds kPause{100};
  while (!is_stopping_.load(std::memory_order_relaxed)) {
    const TimeNs start = clock_.Now();
    fit_path_.SetOwnOrdersMissing(
        start, links_.TakeOwnOrders([&](const OwnOrders& orders) {
          fit_path_.OnOwnOrders(start, orders);
        }));
    const int packets = receiver_.Poll(
        [this](FeedStream stream, std::span<const std::byte> packet) {
          fit_path_.OnFeedPacket(clock_.Now(), stream, packet, *this);
        });
    const TimeNs now = clock_.Now();
    if (fit_path_.fit_path().NextTimer() <= now) fit_path_.OnTimer(now, *this);
    if (packets == 0) std::this_thread::sleep_for(kPause);
  }
} catch (...) {
  // The hot path goes on without new surfaces.
  error_ = std::current_exception();
}

}  // namespace strikeline

#endif  // STRIKELINE_LIVE_LIVE_FITTER_H_
