#ifndef STRIKELINE_MAKER_EDGE_RATE_H_
#define STRIKELINE_MAKER_EDGE_RATE_H_

#include "base/math_functions.h"
#include "base/time.h"

namespace strikeline {

// What the market maker earns per second while it quotes, as a moving average
// in which each trade fades with a time constant of 10 s. Time without quotes
// does not count, because it says nothing about what quotes earn.
class EdgeRate {
 public:
  explicit EdgeRate(double initial) : rate_(initial) {}

  void SetQuoting(TimeNs now, bool is_quoting) {
    if (is_quoting == is_quoting_) return;
    if (is_quoting_) quoted_ += now - since_;
    is_quoting_ = is_quoting;
    since_ = now;
  }

  void OnTrade(TimeNs now, double edge) {
    rate_ = At(now) + edge / kTimeConstant;
    quoted_ = 0;
    since_ = now;
  }

  [[nodiscard]] double At(TimeNs now) const {
    const TimeNs quoted = quoted_ + (is_quoting_ ? now - since_ : 0);
    const double seconds =
        static_cast<double>(quoted) / static_cast<double>(kSecond);
    return rate_ * Exp(-seconds / kTimeConstant);
  }

 private:
  static constexpr double kTimeConstant = 10;  // seconds

  double rate_;
  bool is_quoting_ = false;
  TimeNs since_ = 0;  // the last change of is_quoting_ or rate_
  TimeNs quoted_ =
      0;  // since the last change of rate_, without the running span
};

}  // namespace strikeline

#endif  // STRIKELINE_MAKER_EDGE_RATE_H_
