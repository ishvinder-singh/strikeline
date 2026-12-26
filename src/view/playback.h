#ifndef STRIKELINE_VIEW_PLAYBACK_H_
#define STRIKELINE_VIEW_PLAYBACK_H_

#include <cstdint>
#include <vector>

#include "base/time.h"

namespace strikeline {

// Which moment of a run the viewer shows.
class Playback {
 public:
  static constexpr double kSlowest = 0.0001;
  static constexpr double kFastest = 100;

  // At the end of a live run, the playback stays there while the run grows.
  explicit Playback(bool is_live = false)
      : is_live_(is_live), mode_(is_live ? Mode::kFollowing : Mode::kPaused) {}

  // Goes on by the time that has passed for the user. `end` is that of the run.
  void Advance(double seconds, TimeNs end);

  void Play() { mode_ = Mode::kPlaying; }
  void Pause() { mode_ = Mode::kPaused; }
  // Goes to the end of a live run.
  void Follow() { mode_ = Mode::kFollowing; }
  void Seek(TimeNs time);
  // Pauses at the first of these ascending times that is later than now. If
  // there is none, nothing changes.
  void JumpToNext(const std::vector<TimeNs>& times);
  void SetSpeed(double speed);

  [[nodiscard]] TimeNs now() const { return now_; }
  [[nodiscard]] double speed() const { return speed_; }  // 1: real time
  [[nodiscard]] bool is_live() const { return is_live_; }
  [[nodiscard]] bool is_paused() const { return mode_ == Mode::kPaused; }
  [[nodiscard]] bool is_following() const { return mode_ == Mode::kFollowing; }

 private:
  enum class Mode : std::uint8_t { kPaused, kPlaying, kFollowing };

  bool is_live_;
  Mode mode_;
  TimeNs now_ = 0;
  double rest_ = 0;  // less than a nanosecond
  double speed_ = 1;
};

}  // namespace strikeline

#endif  // STRIKELINE_VIEW_PLAYBACK_H_
