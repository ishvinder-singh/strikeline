#include "sim/invariants.h"

#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "base/time.h"
#include "base/types.h"
#include "book/order_book.h"
#include "exchange/exchange_config.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "journal/records.h"
#include "protocol/feed_messages.h"
#include "protocol/order_messages.h"
#include "tests/exchange/test_market.h"
#include "tests/protocol/packet_builder.h"
#include "tests/reference/reference_oracle.h"

// Each invariant must be able to fail.

namespace strikeline {
namespace {

using ::testing::HasSubstr;

// The violated invariant, or "none".
std::string Name(const Invariants& invariants) {
  const auto& violation = invariants.violation();
  return violation ? violation->invariant : "none";
}

Record Request(TimeNs time, MessageType type = MessageType::kMassQuote,
               std::uint8_t reason = 0) {
  return MakeRecord(
      time, Actor::kExchange,
      RequestHandled{.participant = kSniper,
                     .message_type = static_cast<std::uint8_t>(type),
                     .reject_reason = reason});
}

class InvariantsTest : public testing::Test {
 protected:
  static ExchangeConfig Config() {
    ExchangeConfig config = SmallExchange();  // kSniper may send 2 per second
    config.throttle_window = 100;
    return config;
  }
  TestMarket market_{Config()};
  Invariants invariants_{Config(), nullptr, 1};
};

TEST_F(InvariantsTest, CountsTheRequestsInTheWindow) {
  invariants_.OnRecord(Request(0));
  invariants_.OnRecord(Request(50));
  // None of these counts.
  invariants_.OnRecord(Request(60, MessageType::kMassQuote, 3));
  invariants_.OnRecord(Request(60, MessageType::kHeartbeat));
  invariants_.OnRecord(Request(100));
  EXPECT_EQ(Name(invariants_), "none");
  // An order that a later step rejects does.
  invariants_.OnRecord(Request(149, MessageType::kNewOrder, 5));
  EXPECT_EQ(Name(invariants_), "message_limit");
  EXPECT_EQ(invariants_.violation().value_or(Violation{}).time, 149);
}

TEST_F(InvariantsTest, ANewEpochStartsANewWindow) {
  invariants_.OnRecord(Request(0));
  invariants_.OnRecord(Request(0));
  invariants_.OnRecord(MakeRecord(1, Actor::kExchange, EpochStarted{}));
  invariants_.OnRecord(Request(1));
  invariants_.OnRecord(Request(1));
  EXPECT_EQ(Name(invariants_), "none");
}

TEST_F(InvariantsTest, ComparesTheTradesOfRecordsAndFeed) {
  const MatchMade match{
      .trade_id = 7, .price = Price(10), .qty = 3, .instrument = 1};
  const OrderExecute good{
      .instrument = 1, .trade_id = 7, .price = Price(10), .qty = 3};
  // The violation if the exchange records a match and publishes `trades`.
  const auto violated = [&](const auto&... trades) {
    Invariants invariants(Config(), nullptr, 1);
    invariants.OnRecord(MakeRecord(5, Actor::kExchange, match));
    invariants.OnIncrementalPacket(
        5, Product::kOptions,
        MakePacket({.seq = 1, .epoch = 1, .channel = Product::kOptions},
                   trades...),
        market_.exchange());
    invariants.OnExchangeIdle(5, market_.exchange());
    return Name(invariants);
  };
  EXPECT_EQ(violated(good), "none");
  EXPECT_EQ(violated(), "trades");
  EXPECT_EQ(violated(good, good), "trades");
  OrderExecute other = good;
  other.trade_id = 8;
  EXPECT_EQ(violated(other), "trades");
  other = good;
  other.price = Price(20);
  EXPECT_EQ(violated(other), "trades");
  other = good;
  other.qty = 2;
  EXPECT_EQ(violated(other), "trades");
  other = good;
  other.instrument = 2;
  EXPECT_EQ(violated(other), "trades");
}

TEST_F(InvariantsTest, ComparesTheBookOfAClient) {
  const OrderBook book(kFutureId, 1, 16);
  market_.MoveFuture(1'025);
  invariants_.OnIncrementalPacket(5, Product::kFuture,
                                  MakePacket({.seq = 1,
                                              .epoch = 1,
                                              .channel = Product::kFuture,
                                              .flags = kLastPacket}),
                                  market_.exchange());
  // Before the first packet there is nothing to compare.
  invariants_.OnClientBook(
      9, Product::kFuture,
      {.last_packet = {.epoch = 1, .seq = 0}, .book = &book});
  EXPECT_EQ(Name(invariants_), "none");
  EXPECT_EQ(invariants_.digests_checked(), 0u);
  invariants_.OnClientBook(
      9, Product::kFuture,
      {.last_packet = {.epoch = 1, .seq = 1}, .book = &book});
  EXPECT_EQ(Name(invariants_), "client_book");
}

TEST_F(InvariantsTest, ChecksEveryBookOfAClientThatIsFarBehind) {
  constexpr std::uint64_t kPackets = 10'000;
  const PacketHeader header{
      .epoch = 1, .channel = Product::kFuture, .flags = kLastPacket};
  const OrderBook empty(kFutureId, 1, 16);
  for (std::uint64_t seq = 1; seq <= kPackets; ++seq) {
    PacketHeader next = header;
    next.seq = seq;
    invariants_.OnIncrementalPacket(5, Product::kFuture, MakePacket(next),
                                    market_.exchange());
  }
  for (std::uint64_t seq = 1; seq <= kPackets; ++seq) {
    invariants_.OnClientBook(
        9, Product::kFuture,
        {.last_packet = {.epoch = 1, .seq = seq}, .book = &empty});
  }
  EXPECT_EQ(Name(invariants_), "none");
  EXPECT_EQ(invariants_.digests_checked(), kPackets);
}

TEST_F(InvariantsTest, AClientMustNotIgnoreWhatItHasHeard) {
  const OrderBook book(kFutureId, 1, 16);
  const auto believe = [&](std::uint16_t epoch, std::uint64_t seq) {
    invariants_.OnClientBook(
        9, Product::kFuture,
        {.last_packet = {.epoch = epoch, .seq = seq}, .book = &book});
  };
  invariants_.OnDelivery(
      Product::kFuture, {.seq = 5, .epoch = 1, .kind = PacketKind::kHeartbeat});
  // Late packets, and the number of a snapshot packet.
  invariants_.OnDelivery(Product::kFuture, {.seq = 3, .epoch = 1});
  invariants_.OnDelivery(
      Product::kFuture, {.seq = 80, .epoch = 1, .kind = PacketKind::kSnapshot});
  invariants_.OnDelivery(Product::kOptions, {.seq = 70, .epoch = 1});
  believe(1, 5);
  EXPECT_EQ(Name(invariants_), "none");
  invariants_.OnDelivery(Product::kFuture, {.seq = 1, .epoch = 2});
  believe(2, 1);
  EXPECT_EQ(Name(invariants_), "none");
  believe(1, 90);
  EXPECT_EQ(Name(invariants_), "client_sync");
}

TEST_F(InvariantsTest, ComparesTheBookOfTheOracle) {
  ReferenceOracle oracle(Config());
  Invariants invariants(Config(), &oracle, 2);
  oracle.OnFutureMove(0, Price(1'025));
  market_.MoveFuture(1'025);
  invariants.OnEnd(0, market_.exchange());
  EXPECT_EQ(Name(invariants), "none");
  // The oracle misses a request.
  market_.EnterQuotes(kQuoter, {BidOnly(1, 100, 5)});
  invariants.OnRecord(Request(0));
  invariants.OnExchangeIdle(0, market_.exchange());
  EXPECT_EQ(Name(invariants), "none");
  invariants.OnRecord(Request(0));
  invariants.OnExchangeIdle(0, market_.exchange());
  EXPECT_EQ(Name(invariants), "exchange_book");
  EXPECT_THAT(invariants.violation().value_or(Violation{}).what,
              HasSubstr("order 3 is not in the reference exchange"));
}

}  // namespace
}  // namespace strikeline
