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

TEST_F(InvariantsTest, ComparesTheVolumeOfMatchesAndFeed) {
  invariants_.OnRecord(MakeRecord(5, Actor::kExchange, MatchMade{.qty = 3}));
  invariants_.OnIncrementalPacket(
      Product::kOptions,
      MakePacket({.seq = 1, .epoch = 1, .channel = Product::kOptions},
                 OrderExecute{.instrument = 1, .qty = 3}),
      market_.exchange());
  invariants_.OnExchangeIdle(5, market_.exchange());
  EXPECT_EQ(Name(invariants_), "none");
  invariants_.OnRecord(MakeRecord(6, Actor::kExchange, MatchMade{.qty = 1}));
  invariants_.OnExchangeIdle(6, market_.exchange());
  EXPECT_EQ(Name(invariants_), "volume");
}

TEST_F(InvariantsTest, ComparesTheBookOfAClient) {
  const OrderBook book(kFutureId, 1, 16);
  market_.MoveFuture(1'025);
  invariants_.OnIncrementalPacket(Product::kFuture,
                                  MakePacket({.seq = 1,
                                              .epoch = 1,
                                              .channel = Product::kFuture,
                                              .flags = kLastPacket}),
                                  market_.exchange());
  // Packet 1 of another epoch, and a packet that ends no transaction.
  invariants_.OnClientBook(9, Product::kFuture,
                           {.epoch = 2, .last_packet = 1, .book = &book});
  invariants_.OnClientBook(9, Product::kFuture,
                           {.epoch = 1, .last_packet = 2, .book = &book});
  EXPECT_EQ(Name(invariants_), "none");
  EXPECT_EQ(invariants_.digests_checked(), 0u);
  invariants_.OnClientBook(9, Product::kFuture,
                           {.epoch = 1, .last_packet = 1, .book = &book});
  EXPECT_EQ(Name(invariants_), "client_book");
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
