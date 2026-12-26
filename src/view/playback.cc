#include "view/playback.h"

#include <algorithm>
#include <cmath>
#include <vector>

#include "base/time.h"

namespace strikeline {

void Playback::Advance(double seconds, TimeNs end) {
  if (mode_ == Mode::kFollowing) now_ = end;
  if (mode_ != Mode::kPlaying) return;
  const double passed = seconds * speed_ * static_cast<double>(kSecond) + rest_;
  const double whole = std::floor(passed);
  if (whole >= static_cast<double>(end - now_)) {
    now_ = std::max(now_, end);
    rest_ = 0;
    mode_ = is_live_ ? Mode::kFollowing : Mode::kPaused;
    return;
  }
  now_ += static_cast<TimeNs>(whole);
  rest_ = passed - whole;
}

void Playback::Seek(TimeNs time) {
  now_ = std::max(time, TimeNs{0});
  rest_ = 0;
  if (mode_ == Mode::kFollowing) mode_ = Mode::kPaused;
}

void Playback::JumpToNext(const std::vector<TimeNs>& times) {
  const auto next = std::upper_bound(times.begin(), times.end(), now_);
  if (next == times.end()) return;
  Seek(*next);
  Pause();
}

void Playback::SetSpeed(double speed) {
  speed_ = std::clamp(speed, kSlowest, kFastest);
}

}  // namespace strikeline
