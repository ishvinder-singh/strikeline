#include "maker/message_budget.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>

#include "base/random.h"
#include "base/time.h"
#include "exchange/sliding_window.h"

namespace strikeline {
namespace {

MessageBudget MakeBudget(std::uint32_t limit) {
  return MessageBudget(
      {.limit = limit, .window = 100, .jitter_allowance = 2, .backoff = 50});
}

TEST(MessageBudget, CountsSendsInItsWindow) {
  MessageBudget budget = MakeBudget(3);
  EXPECT_EQ(budget.Available(0), 3u);
  budget.OnSend(10);
  budget.OnSend(10);
  budget.OnSend(20);
  EXPECT_EQ(budget.Available(20), 0u);
  EXPECT_EQ(budget.Available(111), 0u);
  EXPECT_EQ(budget.Available(112), 2u);
  EXPECT_EQ(budget.Available(122), 3u);

  EXPECT_EQ(budget.WhenAvailable(20, 0), 20);
  EXPECT_EQ(budget.WhenAvailable(20, 1), 112);
  EXPECT_EQ(budget.WhenAvailable(20, 2), 112);
  EXPECT_EQ(budget.WhenAvailable(20, 3), 122);
  EXPECT_EQ(budget.WhenAvailable(115, 2), 115);
  EXPECT_EQ(budget.WhenAvailable(20, 4), kNever);
}

TEST(MessageBudget, ForgetsTheOldestSendBeyondTheLimit) {
  MessageBudget budget = MakeBudget(2);
  for (const TimeNs time : {10, 20, 30}) budget.OnSend(time);
  EXPECT_EQ(budget.Available(121), 0u);
  EXPECT_EQ(budget.Available(122), 1u);
  EXPECT_EQ(budget.Available(132), 2u);
}

TEST(MessageBudget, BacksOffAfterARejection) {
  MessageBudget budget = MakeBudget(3);
  budget.OnSend(10);
  budget.OnThrottled(30);
  EXPECT_EQ(budget.Available(79), 0u);
  EXPECT_EQ(budget.Available(80), 2u);
  EXPECT_EQ(budget.WhenAvailable(30, 1), 80);
  EXPECT_EQ(budget.WhenAvailable(30, 3), 112);
}

TEST(MessageBudget, TakesOverTheExchangesCountAtTheLogon) {
  MessageBudget budget = MakeBudget(3);
  for (const TimeNs time : {10, 20, 30}) budget.OnSend(time);
  budget.OnLogon(40, 1);
  EXPECT_EQ(budget.Available(40), 2u);
  EXPECT_EQ(budget.Available(141), 2u);
  EXPECT_EQ(budget.Available(142), 3u);
  budget.OnLogon(150, 1'000);  // more than possible
  EXPECT_EQ(budget.Available(251), 0u);
  EXPECT_EQ(budget.Available(252), 3u);
}

// Sends as much as the budget allows, over a connection whose delay varies by
// the allowance. The exchange's own window must accept everything.
TEST(Budget, NeverThrottledWithinAllowance) {
  for (std::uint64_t seed = 1; seed <= 200; ++seed) {
    Random random(seed, 0, 0);
    constexpr TimeNs kWindow = 10'000;
    const auto limit = static_cast<std::uint32_t>(1 + random.Index(20));
    const TimeNs allowance = random.Index(2'000);
    MessageBudget budget({.limit = limit,
                          .window = kWindow,
                          .jitter_allowance = allowance,
                          .backoff = 0});
    SlidingWindow exchange(limit, kWindow);
    TimeNs now = 0;
    TimeNs last_arrival = 0;
    for (int i = 0; i < 2'000; ++i) {
      // Mostly at the first moment that is allowed.
      now = budget.WhenAvailable(now, 1);
      if (random.Index(10) == 0) now += random.Index(kWindow);
      ASSERT_GT(budget.Available(now), 0u);
      budget.OnSend(now);
      const TimeNs delay = 500 + random.Index(allowance + 1);
      // The connection keeps the order.
      last_arrival = std::max(last_arrival, now + delay);
      ASSERT_TRUE(exchange.Accept(last_arrival)) << "seed " << seed;
    }
  }
}

}  // namespace
}  // namespace strikeline
