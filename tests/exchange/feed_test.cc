#include <cstdint>
#include <vector>

#include "base/time.h"
#include "base/types.h"
#include "exchange/exchange_config.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "protocol/feed_messages.h"
#include "protocol/order_messages.h"
#include "tests/exchange/test_market.h"

// FeedChecker looks at every packet in all tests of the exchange: numbers,
// flags, equal lines, digests, and whether the packets alone give the
// exchange's book. The tests here make sure that each case occurs.

namespace strikeline {
namespace {

using ::testing::ElementsAre;
using ::testing::Field;
using ::testing::IsEmpty;
using ::testing::SizeIs;

constexpr Product kFuture = Product::kFuture;
constexpr Product kOptions = Product::kOptions;

std::vector<QuoteEntry> ManyQuotes(InstrumentId count) {
  std::vector<QuoteEntry> entries;
  for (InstrumentId option = 1; option <= count; ++option)
    entries.push_back(Quote(option, 100, 5, 110, 5));
  return entries;
}

ExchangeConfig ManyOptions() {
  ExchangeConfig config = SmallExchange();
  config.option_count = 100;
  config.snapshot_interval_future = config.snapshot_interval_options = 0;
  return config;
}

TEST(Feed, LinesAreIdentical) {
  TestMarket market(ManyOptions());
  market.EnterQuotes(kQuoter, ManyQuotes(100));
  market.MoveFuture(10'025);
  market.Advance(10 * kMillisecond);
  // TestMarket compares line B with line A after every step.
  EXPECT_THAT(market.feed(kOptions).TakeHeaders(), SizeIs(4 + 10));
  EXPECT_THAT(market.feed(kFuture).TakeHeaders(), SizeIs(1 + 10));
}

TEST(Feed, SequenceIsContiguous) {
  TestMarket market;
  const auto numbers = [&](Product channel) {
    std::vector<std::uint64_t> result;
    for (const PacketHeader& header : market.feed(channel).TakeHeaders())
      result.push_back(header.seq);
    return result;
  };
  market.MoveFuture(10'025);
  market.EnterQuotes(kQuoter, ManyQuotes(2));
  market.MoveFuture(10'075);
  market.MoveFuture(10'125);
  EXPECT_THAT(numbers(kFuture), ElementsAre(1, 2, 3));
  EXPECT_THAT(numbers(kOptions), ElementsAre(1));
  market.Restart();
  market.MoveFuture(10'025);
  EXPECT_THAT(numbers(kFuture), ElementsAre(1));
}

TEST(Feed, SplitsLargeTransactions) {
  TestMarket market(ManyOptions());
  // 57 messages of 24 bytes fit into a packet.
  market.EnterQuotes(kQuoter, ManyQuotes(100));
  EXPECT_THAT(market.feed(kOptions).TakeHeaders(),
              ElementsAre(AllOf(Field(&PacketHeader::msg_count, 57),
                                Field(&PacketHeader::flags, 0)),
                          AllOf(Field(&PacketHeader::msg_count, 57),
                                Field(&PacketHeader::flags, 0)),
                          AllOf(Field(&PacketHeader::msg_count, 57),
                                Field(&PacketHeader::flags, 0)),
                          AllOf(Field(&PacketHeader::msg_count, 29),
                                Field(&PacketHeader::flags, kLastPacket))));
  EXPECT_THAT(market.feed(kOptions).TakeTransactions(),
              ElementsAre(SizeIs(200)));
}

TEST(Feed, FullPacketEndsItsTransaction) {
  ExchangeConfig config = ManyOptions();
  config.max_quote_entries = 43;
  TestMarket market(config);
  const ConnectionId anna = market.LogOn(kAnna);
  market.SendQuotes(anna, ManyQuotes(43));
  market.feed(kOptions).TakeHeaders();
  // 86 deletions of 16 bytes and the header are exactly 1,400 bytes.
  market.Send(anna, DeleteAllQuotes{});
  EXPECT_THAT(market.feed(kOptions).TakeHeaders(),
              ElementsAre(AllOf(Field(&PacketHeader::length, 1'400),
                                Field(&PacketHeader::msg_count, 86),
                                Field(&PacketHeader::flags, kLastPacket))));
}

TEST(Feed, HeartbeatRevealsLostTail) {
  ExchangeConfig config = SmallExchange();
  config.heartbeat_interval = 100;
  TestMarket market(config);
  FeedChecker& feed = market.feed(kFuture);
  market.AdvanceTo(99);
  EXPECT_THAT(feed.TakeHeaders(), IsEmpty());
  market.AdvanceTo(150);
  market.MoveFuture(10'025);
  market.MoveFuture(10'075);
  feed.TakeHeaders();
  market.AdvanceTo(249);
  EXPECT_THAT(feed.TakeHeaders(), IsEmpty());
  market.AdvanceTo(350);
  // Both name packet 2, which a receiver may have missed, and use no number.
  const auto heartbeat = [](std::uint64_t time) {
    return AllOf(Field(&PacketHeader::kind, PacketKind::kHeartbeat),
                 Field(&PacketHeader::seq, 2),
                 Field(&PacketHeader::send_time_ns, time));
  };
  EXPECT_THAT(feed.TakeHeaders(), ElementsAre(heartbeat(250), heartbeat(350)));
  market.MoveFuture(10'025);
  EXPECT_THAT(feed.TakeHeaders(), ElementsAre(Field(&PacketHeader::seq, 3)));
}

TEST(Feed, SnapshotRebuildsBook) {
  TestMarket market(ManyOptions());
  market.SendSnapshot(kOptions);  // of an empty book
  EXPECT_EQ(market.feed(kOptions).snapshots(), 1u);

  // Priority must survive too: two orders at one price, the older one smaller.
  const ConnectionId anna = market.LogOn(kAnna);
  market.Send(anna, Buy(1, 7, 100, 1));
  market.EnterQuotes(kQuoter, ManyQuotes(100));
  market.SendSnapshot(kOptions);
  market.SendSnapshot(kFuture);
  EXPECT_EQ(market.feed(kOptions).snapshots(), 2u);
  EXPECT_EQ(market.feed(kFuture).snapshots(), 1u);
}

TEST(Feed, SnapshotMatchesSequence) {
  ExchangeConfig config = SmallExchange();
  config.snapshot_interval_future = 1'000;
  config.snapshot_interval_options = 5'000;
  TestMarket market(config);
  market.AdvanceTo(999);
  EXPECT_EQ(market.feed(kFuture).snapshots(), 0u);
  for (int i = 0; i < 100; ++i) {
    market.MoveFuture(i % 2 == 0 ? 10'025 : 10'075);
    market.EnterQuotes(kQuoter, {Quote(1, 100 + 10 * (i % 2), 5, 200, 5)});
    market.Advance(100);
  }
  // At 10,999: snapshots of the future from 1,000 to 10,000.
  EXPECT_EQ(market.feed(kFuture).snapshots(), 10u);
  EXPECT_EQ(market.feed(kOptions).snapshots(), 2u);
}

TEST(Feed, SnapshotsCanBeSwitchedOff) {
  TestMarket market(ManyOptions());
  market.Advance(kSecond);
  EXPECT_EQ(market.feed(kFuture).snapshots(), 0u);
  market.SendSnapshot(kFuture);
  market.Advance(kSecond);
  EXPECT_EQ(market.feed(kFuture).snapshots(), 1u);
}

TEST(Feed, ExecuteToZeroRemovesOrder) {
  TestMarket market;
  market.EnterQuotes(kQuoter, {AskOnly(1, 100, 5)});
  market.feed(kOptions).TakeTransactions();
  market.EnterOrder(kSniper, Buy(0, 1, 100, 5, kIoc));
  EXPECT_THAT(market.feed(kOptions).TakeTransactions(),
              ElementsAre(ElementsAre(
                  "OrderExecute side=1 instrument=1 order_id=1 trade_id=1 "
                  "price=100 qty=5")));
  EXPECT_EQ(market.feed(kOptions).book().order_count(), 0u);
}

TEST(Feed, IsAnonymous) {
  // The same requests by other participants give the same packets.
  const auto run = [](ParticipantId first, ParticipantId second) {
    TestMarket market;
    const ConnectionId a = market.LogOn(first);
    const ConnectionId b = market.LogOn(second);
    market.SendQuotes(a, {Quote(1, 100, 5, 110, 5)});
    market.Send(b, Buy(1, 1, 110, 7));
    market.SendQuotes(b, {AskOnly(1, 130, 5)});
    market.Disconnect(a);
    return market.feed(kOptions).TakeTransactions();
  };
  const auto transactions = run(kAnna, kBen);
  EXPECT_THAT(transactions, SizeIs(4));
  EXPECT_EQ(transactions, run(kBen, kAnna));
}

TEST(Feed, MessageOrderInTransaction) {
  TestMarket market;
  FeedChecker& options = market.feed(kOptions);
  const ConnectionId anna = market.LogOn(kAnna);
  market.SendQuotes(anna, {Quote(1, 100, 5, 110, 5), Quote(2, 50, 5, 60, 5)});
  market.SendQuotes(anna, {Quote(1, 100, 5, 110, 5)});  // changes nothing
  EXPECT_THAT(options.TakeTransactions(),
              ElementsAre(ElementsAre(
                  "OrderAdd side=0 instrument=1 order_id=1 price=100 qty=5",
                  "OrderAdd side=1 instrument=1 order_id=2 price=110 qty=5",
                  "OrderAdd side=0 instrument=2 order_id=3 price=50 qty=5",
                  "OrderAdd side=1 instrument=2 order_id=4 price=60 qty=5")));

  // Entry by entry: removed sides, then new sides. The bid of option 1 keeps
  // its place, so its reduction stands among the new sides.
  market.SendQuotes(anna, {Quote(2, 40, 5, 70, 5), Quote(1, 100, 2, 120, 5)});
  EXPECT_THAT(options.TakeTransactions(),
              ElementsAre(ElementsAre(
                  "OrderDelete side=0 instrument=2 order_id=3",
                  "OrderDelete side=1 instrument=2 order_id=4",
                  "OrderAdd side=0 instrument=2 order_id=5 price=40 qty=5",
                  "OrderAdd side=1 instrument=2 order_id=6 price=70 qty=5",
                  "OrderDelete side=1 instrument=1 order_id=2",
                  "OrderReduce side=0 instrument=1 order_id=1 new_qty=2",
                  "OrderAdd side=1 instrument=1 order_id=7 price=120 qty=5")));

  // An order: its trades, then its rest.
  market.EnterQuotes(kQuoter, {AskOnly(1, 110, 1)});
  options.TakeTransactions();
  const ConnectionId ben = market.LogOn(kBen);
  market.Send(ben, Buy(1, 1, 120, 8));
  EXPECT_THAT(options.TakeTransactions(),
              ElementsAre(ElementsAre(
                  "OrderExecute side=1 instrument=1 order_id=8 trade_id=1 "
                  "price=110 qty=1",
                  "OrderExecute side=1 instrument=1 order_id=7 trade_id=2 "
                  "price=120 qty=5",
                  "OrderAdd side=0 instrument=1 order_id=9 price=120 qty=2")));

  // Many deletions: sorted like a snapshot, one transaction in each channel.
  market.Send(anna, Buy(1, kFutureId, 100, 1));
  market.Send(anna, Buy(2, kFutureId, 150, 1));
  market.feed(kFuture).TakeTransactions();
  market.Disconnect(anna);
  EXPECT_THAT(
      market.feed(kFuture).TakeTransactions(),
      ElementsAre(ElementsAre("OrderDelete side=0 instrument=0 order_id=11",
                              "OrderDelete side=0 instrument=0 order_id=10")));
  EXPECT_THAT(
      options.TakeTransactions(),
      ElementsAre(ElementsAre("OrderDelete side=0 instrument=1 order_id=1",
                              "OrderDelete side=0 instrument=2 order_id=5",
                              "OrderDelete side=1 instrument=2 order_id=6")));

  // The future: the trade, then the replacement of the order it has hit.
  market.MoveFuture(1'025);
  market.feed(kFuture).TakeTransactions();
  market.EnterOrder(kSniper, Buy(0, kFutureId, 1'050, 10, kIoc));
  EXPECT_THAT(
      market.feed(kFuture).TakeTransactions(),
      ElementsAre(ElementsAre(
          "OrderExecute side=1 instrument=0 order_id=13 trade_id=3 price=1050 "
          "qty=10",
          "OrderDelete side=1 instrument=0 order_id=13",
          "OrderAdd side=1 instrument=0 order_id=15 price=1050 qty=100")));
}

}  // namespace
}  // namespace strikeline
