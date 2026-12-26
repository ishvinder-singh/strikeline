#include "view/playback.h"

#include <gtest/gtest.h>

#include "base/time.h"

namespace strikeline {
namespace {

TEST(Playback, RunsAtTheChosenSpeed) {
  Playback playback;
  playback.Advance(1, kSecond);
  EXPECT_EQ(playback.now(), 0);  // paused at first
  playback.Play();
  playback.Advance(0.25, kSecond);
  EXPECT_EQ(playback.now(), kSecond / 4);
  playback.SetSpeed(0.0001);
  playback.Advance(1, kSecond);
  EXPECT_EQ(playback.now(), kSecond / 4 + 100 * kMicrosecond);
  playback.SetSpeed(1000);
  EXPECT_EQ(playback.speed(), 100);
  playback.Advance(1, kSecond);
  EXPECT_EQ(playback.now(), kSecond);
  EXPECT_TRUE(playback.is_paused());
}

// 144 frames a second at the lowest speed: 694.4 ns each.
TEST(Playback, LosesNoTimeBetweenFrames) {
  Playback playback;
  playback.SetSpeed(Playback::kSlowest);
  playback.Play();
  for (int i = 0; i < 1'440; ++i) playback.Advance(1.0 / 144, kSecond);
  EXPECT_NEAR(static_cast<double>(playback.now()), 1e6, 1);
}

TEST(Playback, JumpsToTheNextTimeAndPauses) {
  Playback playback;
  playback.Play();
  playback.JumpToNext({5, 9});
  EXPECT_EQ(playback.now(), 5);
  EXPECT_TRUE(playback.is_paused());
  playback.JumpToNext({5, 9});
  EXPECT_EQ(playback.now(), 9);
  playback.JumpToNext({5, 9});
  EXPECT_EQ(playback.now(), 9);
}

TEST(Playback, FollowsAGrowingRunUntilTheUserSeeks) {
  Playback playback(true);
  playback.Advance(0.01, 70);
  EXPECT_EQ(playback.now(), 70);
  playback.Seek(20);
  playback.Advance(0.01, 90);
  EXPECT_EQ(playback.now(), 20);
  // Once it has reached the end, it stays there.
  playback.Play();
  playback.Advance(0.01, 90);
  playback.Advance(0.01, 200);
  EXPECT_EQ(playback.now(), 200);
}

}  // namespace
}  // namespace strikeline
