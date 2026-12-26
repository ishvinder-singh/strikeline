#include "live/reaction_timer.h"

#include <gtest/gtest.h>

#include <cstdint>

#include "base/time.h"
#include "journal/records.h"

namespace strikeline {
namespace {

constexpr TimeNs kArrival = 5'000;

Record PolicyRunWith(std::uint32_t urgent, std::uint32_t messages,
                     std::uint8_t deletes_all = 0) {
  return MakeRecord(
      kArrival, Actor::kHotPath,
      PolicyRun{
          .urgent = urgent, .messages = messages, .deletes_all = deletes_all});
}
Record PricedRecord() {
  return MakeRecord(kArrival, Actor::kHotPath, Repriced{.packet = 9});
}

TEST(ReactionTimer, MeasuresUntilTheLastUrgentMessage) {
  ReactionTimer timer(8);
  timer.OnPacket(kArrival);
  EXPECT_TRUE(timer.WantsTimeOf(PricedRecord()));
  timer.OnRecord(PricedRecord(), kArrival + 100);
  // Ten options need two messages. The third one only improves quotes.
  const Record run = PolicyRunWith(10, 3);
  EXPECT_FALSE(timer.WantsTimeOf(run));
  timer.OnRecord(run, 0);
  EXPECT_FALSE(timer.WantsTimeOfCall());
  timer.OnMessage(41);
  EXPECT_TRUE(timer.WantsTimeOfCall());
  timer.OnSent(kArrival + 200);
  timer.OnMessage(42);
  timer.OnSent(kArrival + 300);
  timer.OnMessage(43);
  EXPECT_FALSE(timer.WantsTimeOfCall());
  timer.OnSent(kArrival + 400);

  const auto timing = timer.Finish();
  if (!timing) FAIL() << "nothing measured";
  EXPECT_EQ(timing->packet, 9u);
  EXPECT_EQ(timing->priced, 100u);
  EXPECT_EQ(timing->first_sent, 200u);
  EXPECT_EQ(timing->last_sent, 300u);
  EXPECT_EQ(timing->last_request, 42u);
  EXPECT_EQ(timing->messages, 2u);
}

TEST(ReactionTimer, OneCallMaySendAllMessages) {
  ReactionTimer timer(8);
  timer.OnPacket(kArrival);
  timer.OnRecord(PricedRecord(), kArrival + 100);
  timer.OnRecord(PolicyRunWith(10, 3), 0);
  for (const std::uint32_t request : {41u, 42u, 43u}) timer.OnMessage(request);
  timer.OnSent(kArrival + 250);

  const auto timing = timer.Finish();
  if (!timing) FAIL() << "nothing measured";
  EXPECT_EQ(timing->first_sent, 250u);
  EXPECT_EQ(timing->last_sent, 250u);
  EXPECT_EQ(timing->last_request, 42u);
  EXPECT_EQ(timing->messages, 2u);
}

TEST(ReactionTimer, OneDeletionProtectsAll) {
  ReactionTimer timer(8);
  timer.OnPacket(kArrival);
  timer.OnRecord(PricedRecord(), kArrival + 100);
  timer.OnRecord(PolicyRunWith(20, 1, 1), 0);
  timer.OnMessage(7);
  timer.OnSent(kArrival + 150);
  EXPECT_FALSE(timer.WantsTimeOfCall());
  EXPECT_EQ(timer.Finish().value_or(ReactionTiming{}).messages, 1u);
}

TEST(ReactionTimer, IsSilentWithoutAProtectiveMessage) {
  ReactionTimer timer(8);
  // Nothing was urgent.
  timer.OnPacket(kArrival);
  timer.OnRecord(PricedRecord(), kArrival + 100);
  timer.OnRecord(PolicyRunWith(0, 2), 0);
  timer.OnMessage(1);
  timer.OnSent(kArrival + 200);
  EXPECT_FALSE(timer.Finish());
  // The limit allowed no message.
  timer.OnPacket(kArrival);
  timer.OnRecord(PricedRecord(), kArrival + 100);
  timer.OnRecord(PolicyRunWith(5, 0), 0);
  EXPECT_FALSE(timer.Finish());
  // A timer let the policy run, and not a packet.
  timer.OnRecord(PolicyRunWith(5, 1), 0);
  timer.OnMessage(2);
  timer.OnSent(kArrival + 200);
  timer.OnPacket(kArrival + 1'000);
  EXPECT_FALSE(timer.WantsTimeOfCall());
  EXPECT_FALSE(timer.Finish());
}

}  // namespace
}  // namespace strikeline
