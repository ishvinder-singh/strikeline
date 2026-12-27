#ifndef STRIKELINE_MAKER_FIT_PATH_H_
#define STRIKELINE_MAKER_FIT_PATH_H_

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "base/time.h"
#include "base/types.h"
#include "feed/feed_handler.h"
#include "journal/records.h"
#include "maker/feed_journal.h"
#include "maker/fit_inputs.h"
#include "maker/maker_config.h"
#include "maker/order_ages.h"
#include "maker/own_order_set.h"
#include "maker/path_messages.h"
#include "pricing/contracts.h"
#include "pricing/svi.h"
#include "pricing/svi_fit.h"
#include "protocol/feed_messages.h"

namespace strikeline {

// The part of the market maker that finds the volatility. It follows the
// options' feed and regularly fits a curve to the prices of each expiry.
//
// It has no clock and does no input or output of its own. Everything that it
// does goes to a sink with these functions:
//
//   void SendSurface(const SurfaceUpdate& update);  to HotPath
//   void Journal(const Record& record);
//
// `now` must never go backwards. Unless the configuration asks for a fitted
// volatility, it only keeps the book.
class FitPath {
 public:
  // CheckMakerConfig must accept the configuration.
  FitPath(const MakerConfig& config, const ExchangeRules& rules,
          const Contracts& contracts, TimeNs now);

  template <class Sink>
  void OnFeedPacket(TimeNs now, FeedStream stream,
                    std::span<const std::byte> packet, Sink& sink);
  void OnOwnOrders(const OwnOrders& orders);
  // Whether HotPath has not told of all its orders: before its first logon,
  // after the loss of an answer until the next logon, or because there was no
  // room. Until it has, nothing is fitted.
  void SetOwnOrdersMissing(TimeNs now, bool are_missing) {
    if (are_missing == own_orders_missing_) return;
    own_orders_missing_ = are_missing;
    if (are_missing) {
      // The last fit may have used some of them.
      if (last_settled_ != 0) CountDoubt();
    } else {
      // The news that old orders are gone may reach the book a moment later.
      ages_.Restart(now);
    }
  }
  [[nodiscard]] bool own_orders_missing() const { return own_orders_missing_; }
  template <class Sink>
  void OnTimer(TimeNs now, Sink& sink);
  [[nodiscard]] TimeNs NextTimer() const {
    return std::min({feed_.NextTimer(), next_round_, retry_at_});
  }

  [[nodiscard]] const FeedHandler& feed() const { return feed_; }
  // Of the last fit.
  [[nodiscard]] const FitInputs& inputs() const { return inputs_; }

 private:
  static constexpr int kMaxRetries = 5;  // per round

  // Whether the book shows a real state of the market, in which own orders can
  // be told from others.
  [[nodiscard]] bool CanFit() const {
    return feed_.book_ready() && !feed_.silent() && !own_orders_missing_;
  }
  void CountDoubt() {
    ++doubtful_fits_;
    last_settled_ = 0;
  }
  template <class Sink>
  void Continue(TimeNs now, Sink& sink);
  template <class Sink>
  void Fit(TimeNs now, Sink& sink);
  // Whether to look at this expiry again when its orders have settled.
  [[nodiscard]] bool ShouldRetry(std::size_t expiry) const;
  FitOutcome FitExpiry(TimeNs now, std::size_t expiry, double& error);
  [[nodiscard]] FitOutcome Judge(const SviCurve& curve,
                                 std::size_t expiry) const;

  Contracts contracts_;
  TimeNs interval_;
  TimeNs max_age_;

  FeedHandler feed_;
  OrderAges ages_;
  OwnOrderSet own_orders_;
  bool own_orders_missing_ = true;
  FitInputs inputs_;

  // A round fits every expiry once.
  TimeNs next_round_;
  TimeNs retry_at_ = kNever;
  int retries_ = 0;
  bool is_due_ = false;  // as soon as CanFit() allows it
  std::array<bool, kMaxExpiries> is_open_{};

  // The latest accepted curves
  SurfaceUpdate update_;
  std::array<bool, kMaxExpiries> has_curve_{};

  // How many fits may have taken own orders for those of others, because
  // HotPath learned of these orders too late or never.
  std::uint32_t doubtful_fits_ = 0;
  OrderId last_settled_ = 0;  // in the last fit; 0: already counted
};

// Implementation details below.

template <class Sink>
void FitPath::OnFeedPacket(TimeNs now, FeedStream stream,
                           std::span<const std::byte> packet, Sink& sink) {
  FeedJournal(Actor::kFitPath, Product::kOptions, sink)
      .OnPacket(now, stream, packet, feed_);
  ages_.Update(now, feed_.book().highest_id());
  Continue(now, sink);
}

template <class Sink>
void FitPath::OnTimer(TimeNs now, Sink& sink) {
  FeedJournal(Actor::kFitPath, Product::kOptions, sink).OnTimer(now, feed_);
  Continue(now, sink);
}

template <class Sink>
void FitPath::Continue(TimeNs now, Sink& sink) {
  if (now >= next_round_) {
    next_round_ += ((now - next_round_) / interval_ + 1) * interval_;
    retry_at_ = kNever;
    retries_ = 0;
    is_due_ = true;
    is_open_.fill(true);
  } else if (now >= retry_at_) {
    retry_at_ = kNever;
    ++retries_;
    is_due_ = true;
  }
  if (is_due_ && CanFit()) {
    is_due_ = false;
    Fit(now, sink);
  }
}

template <class Sink>
void FitPath::Fit(TimeNs now, Sink& sink) {
  last_settled_ = ages_.SettledAt(now);
  inputs_.Read(feed_.book(), own_orders_, last_settled_);
  own_orders_.RemoveGone(feed_.book().highest_id());

  bool has_news = false;
  const std::size_t expiries = contracts_.expiries().size();
  for (std::size_t i = 0; i < expiries; ++i) {
    if (!is_open_[i]) continue;
    if (ShouldRetry(i)) {
      const TimeNs settled = ages_.WhenSettled(inputs_.expiry(i).unsettled);
      retry_at_ = retry_at_ == kNever ? settled : std::max(retry_at_, settled);
      continue;
    }
    is_open_[i] = false;
    double error = 0;
    const FitOutcome outcome = FitExpiry(now, i, error);
    sink.Journal(MakeRecord(now, Actor::kFitPath,
                            FitDone{.future = inputs_.expiry(i).future,
                                    .error = error,
                                    .packet = feed_.next_seq() - 1,
                                    .doubtful_fits = doubtful_fits_,
                                    .options = static_cast<std::uint16_t>(
                                        inputs_.expiry(i).points.size()),
                                    .expiry = static_cast<std::uint8_t>(i),
                                    .outcome = outcome}));
    for (const SviPoint& point : inputs_.expiry(i).points) {
      sink.Journal(MakeRecord(now, Actor::kFitPath,
                              FitPoint{.k = point.k,
                                       .variance = point.variance,
                                       .weight = point.weight,
                                       .expiry = i}));
    }
    if (outcome != FitOutcome::kAccepted) continue;
    has_news = true;
    const SviCurve& curve = update_.surface.curves[i];
    sink.Journal(MakeRecord(now, Actor::kFitPath,
                            CurveAccepted{.a = curve.a,
                                          .b = curve.b,
                                          .rho = curve.rho,
                                          .m = curve.m,
                                          .sigma = curve.sigma,
                                          .expiry = i}));
  }
  const bool is_complete =
      std::ranges::count(has_curve_, true) == std::ssize(contracts_.expiries());
  if (has_news && is_complete) sink.SendSurface(update_);
}

}  // namespace strikeline

#endif  // STRIKELINE_MAKER_FIT_PATH_H_
