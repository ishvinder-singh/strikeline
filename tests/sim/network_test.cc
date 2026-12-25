#include "sim/network.h"

#include "base/time.h"
#include "base/types.h"
#include "gtest/gtest.h"
#include "protocol/feed_messages.h"
#include "sim/faults.h"
#include "sim/sim_config.h"

namespace strikeline {
namespace {

constexpr Product kFuture = Product::kFuture;
constexpr Product kOptions = Product::kOptions;
constexpr FeedStream kLineA = FeedStream::kLineA;
constexpr FeedStream kLineB = FeedStream::kLineB;
constexpr PacketKind kIncremental = PacketKind::kIncremental;
constexpr PacketKind kHeartbeat = PacketKind::kHeartbeat;

SimConfig WithoutJitter() {
  SimConfig config;
  config.delay_jitter = 0;
  return config;
}

TEST(Network, DelaysEveryStream) {
  Network network(WithoutJitter());
  const auto time = [&](FeedStream stream) {
    return network.SendPacket(1'000, kFuture, stream, kIncremental).time;
  };
  EXPECT_EQ(time(kLineA), 11'000);
  EXPECT_EQ(time(kLineB), 13'000);
  EXPECT_EQ(time(FeedStream::kSnapshot), 11'000);
  EXPECT_EQ(network.SendToExchange(1'000), 11'000);
  EXPECT_EQ(network.SendToClient(2'000), 12'000);
}

TEST(Network, JitterKeepsTheOrder) {
  constexpr int kCount = 100'000;
  Network network(SimConfig{});
  TimeNs last = 0;
  double sum = 0;
  for (int i = 0; i < kCount; ++i) {
    // Far enough apart that no message waits for the one before.
    const TimeNs now = i * (100 * kMicrosecond);
    sum += static_cast<double>(network.SendToExchange(now) - now);
    // Close together, some have to wait.
    const TimeNs arrival =
        network.SendPacket(i * TimeNs{100}, kFuture, kLineA, kIncremental).time;
    ASSERT_GE(arrival, last);
    ASSERT_GE(arrival, i * TimeNs{100} + 10 * kMicrosecond);
    last = arrival;
  }
  EXPECT_NEAR(sum / kCount, 11'000, 20);
}

TEST(Network, LossBeginsWithAPacketThatChangesTheBook) {
  Network network(WithoutJitter());
  network.Begin({.type = FaultType::kBurst, .line_a = true, .count = 2});
  const auto copies = [&](Product channel, FeedStream line, PacketKind kind) {
    return network.SendPacket(0, channel, line, kind).copies;
  };
  EXPECT_EQ(copies(kFuture, kLineA, kHeartbeat), 1);
  EXPECT_EQ(copies(kFuture, kLineA, kIncremental), 0);
  EXPECT_EQ(copies(kFuture, kLineB, kIncremental), 1);
  EXPECT_EQ(copies(kFuture, kLineA, kHeartbeat), 0);
  EXPECT_EQ(copies(kFuture, kLineA, kIncremental), 1);
  // The other channel has its own packets.
  EXPECT_EQ(copies(kOptions, kLineA, kIncremental), 0);
}

TEST(Network, DelaysOrRepeatsOnePacket) {
  Network network(WithoutJitter());
  network.Begin(
      {.type = FaultType::kRepeatOrDelay, .line_b = true, .duration = 5'000});
  // The next one overtakes it.
  EXPECT_EQ(network.SendPacket(0, kFuture, kLineB, kIncremental).time, 17'000);
  EXPECT_EQ(network.SendPacket(100, kFuture, kLineB, kIncremental).time,
            12'100);
  network.Begin(
      {.type = FaultType::kRepeatOrDelay, .line_b = true, .count = 2});
  EXPECT_EQ(network.SendPacket(200, kFuture, kLineB, kIncremental).copies, 3);
  EXPECT_EQ(network.SendPacket(200, kFuture, kLineB, kIncremental).copies, 1);
}

TEST(Network, KnowsWhenAFaultLastDidHarm) {
  Network network(WithoutJitter());
  const auto send = [&](TimeNs now, FeedStream stream, PacketKind kind) {
    network.SendPacket(now, kFuture, stream, kind);
    return network.last_harm();
  };
  network.Begin({.type = FaultType::kLostPacket, .line_a = true, .count = 1});
  EXPECT_EQ(send(100, kLineA, kHeartbeat), 0);
  EXPECT_EQ(send(200, kLineB, kIncremental), 0);
  EXPECT_EQ(send(300, kLineA, kIncremental), 300);
  EXPECT_EQ(send(400, kLineA, kIncremental), 300);
  network.Begin({.start = 500,
                 .type = FaultType::kDeadLine,
                 .line_b = true,
                 .duration = 100});
  EXPECT_EQ(send(599, kLineB, kHeartbeat), 599);
  EXPECT_EQ(send(600, kLineB, kHeartbeat), 599);
  // Until the packet arrives: 10 us and the delay.
  network.Begin(
      {.type = FaultType::kRepeatOrDelay, .line_a = true, .duration = 5'000});
  EXPECT_EQ(send(700, kLineA, kIncremental), 15'700);
  EXPECT_EQ(send(800, kLineA, kIncremental), 15'700);
  network.Begin(
      {.type = FaultType::kRepeatOrDelay, .line_a = true, .count = 1});
  EXPECT_EQ(send(20'000, kLineA, kIncremental), 30'000);
  network.Begin({.type = FaultType::kLostSnapshots, .count = 1});
  EXPECT_EQ(send(40'000, FeedStream::kSnapshot, PacketKind::kSnapshot), 40'000);
  EXPECT_EQ(send(50'000, FeedStream::kSnapshot, PacketKind::kSnapshot), 40'000);
}

TEST(Network, DeadLinesLoseEverythingButSnapshots) {
  Network network(WithoutJitter());
  network.Begin({.start = 100,
                 .type = FaultType::kDeadLines,
                 .line_a = true,
                 .line_b = true,
                 .duration = 50});
  const auto copies = [&](TimeNs now, FeedStream stream) {
    return network.SendPacket(now, kOptions, stream, kHeartbeat).copies;
  };
  EXPECT_EQ(copies(149, kLineA), 0);
  EXPECT_EQ(copies(149, kLineB), 0);
  EXPECT_EQ(copies(149, FeedStream::kSnapshot), 1);
  EXPECT_EQ(copies(150, kLineA), 1);
  network.Begin({.type = FaultType::kLostSnapshots, .count = 1});
  EXPECT_EQ(copies(200, FeedStream::kSnapshot), 0);
  EXPECT_EQ(copies(200, FeedStream::kSnapshot), 1);
  EXPECT_EQ(copies(200, kLineA), 1);
}

TEST(Network, StallHoldsBothDirections) {
  Network network(WithoutJitter());
  network.Begin(
      {.start = 0, .type = FaultType::kStall, .duration = kMillisecond});
  EXPECT_EQ(network.SendToExchange(0), kMillisecond);
  EXPECT_EQ(network.SendToClient(500), kMillisecond);
  EXPECT_EQ(network.SendToExchange(kMillisecond), kMillisecond + 10'000);
  EXPECT_EQ(network.SendPacket(0, kFuture, kLineA, kIncremental).time, 10'000);
}

}  // namespace
}  // namespace strikeline
