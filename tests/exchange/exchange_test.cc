#include "exchange/exchange.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string>
#include <vector>

#include "base/time.h"
#include "base/types.h"
#include "exchange/exchange_config.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "protocol/order_messages.h"
#include "tests/exchange/test_market.h"

// Status bytes of a MassQuoteAck, with the bid in the lower half:
// 17 = both new, 34 = both kept, 51 = both deleted, 85 = both bad.

namespace strikeline {
namespace {

using ::testing::ElementsAre;
using ::testing::IsEmpty;
using ::testing::SizeIs;

constexpr Product kOptions = Product::kOptions;

TEST(Exchange, PriceTimePriority) {
  TestMarket market;
  const ConnectionId anna = market.LogOn(kAnna);
  const ConnectionId ben = market.LogOn(kBen);
  const ConnectionId carla = market.LogOn(kCarla);
  market.Send(anna, Sell(1, 1, 110, 5));    // order 1
  market.Send(ben, Sell(1, 1, 100, 5));     // order 2: a better price
  market.Send(anna, Sell(2, 1, 100, 5));    // order 3: later at that price
  market.Send(carla, Buy(1, 2, 110, 100));  // order 4: another option
  market.Take(anna);
  market.Take(ben);
  market.Take(carla);

  market.Send(carla, Buy(2, 1, 110, 12, kIoc));
  // Each trade has the price of the resting order.
  EXPECT_THAT(
      market.Take(carla),
      ElementsAre(
          "OrderAck client_order_id=2 order_id=5 request_seq=3 status=0",
          "Fill order_id=5 client_order_id=2 trade_id=1 price=100 "
          "qty=5 leaves_qty=7 instrument=1 side=0 is_quote=0",
          "Fill order_id=5 client_order_id=2 trade_id=2 price=100 "
          "qty=5 leaves_qty=2 instrument=1 side=0 is_quote=0",
          "Fill order_id=5 client_order_id=2 trade_id=3 price=110 "
          "qty=2 leaves_qty=0 instrument=1 side=0 is_quote=0"));
  EXPECT_THAT(market.Take(ben),
              ElementsAre("Fill order_id=2 client_order_id=1 trade_id=1 "
                          "price=100 qty=5 leaves_qty=0 instrument=1 side=1 "
                          "is_quote=0"));
  EXPECT_THAT(market.Take(anna),
              ElementsAre("Fill order_id=3 client_order_id=2 trade_id=2 "
                          "price=100 qty=5 leaves_qty=0 instrument=1 side=1 "
                          "is_quote=0",
                          "Fill order_id=1 client_order_id=1 trade_id=3 "
                          "price=110 qty=2 leaves_qty=3 instrument=1 side=1 "
                          "is_quote=0"));
  EXPECT_THAT(market.Book(kOptions),
              ElementsAre("1 ask 110x3 #1", "2 bid 110x100 #4"));
}

TEST(Exchange, RejectsBadPriceAndQuantity) {
  TestMarket market;
  const ConnectionId anna = market.LogOn(kAnna);
  market.Take(anna);
  const auto reason = [&](const NewOrder& order) {
    market.Send(anna, order);
    const std::vector<std::string> answer = market.Take(anna);
    const std::string text = answer.empty() ? "" : answer[0];
    return text.substr(0, 6) == "Reject" ? text.substr(text.find("reason=") + 7)
                                         : text.substr(0, text.find(' '));
  };
  // Options have a tick of 10, the future one of 50.
  EXPECT_EQ(reason(Buy(1, 1, 15, 1)), "5");
  EXPECT_EQ(reason(Buy(1, 1, 0, 1)), "5");
  EXPECT_EQ(reason(Buy(1, 1, -10, 1)), "5");
  EXPECT_EQ(reason(Buy(1, kFutureId, 110, 1)), "5");
  EXPECT_EQ(reason(Buy(1, 1, 10, 0)), "6");
  EXPECT_EQ(reason(Buy(1, 1, 10, -1)), "6");
  EXPECT_EQ(reason(Buy(1, 1, 10, 10'001)), "6");
  EXPECT_EQ(reason(Buy(1, 5, 10, 1)), "4");
  EXPECT_EQ(reason(Buy(0, 1, 10, 1)), "8");
  NewOrder bad_side = Buy(1, 1, 10, 1);
  bad_side.side = Side{2};
  EXPECT_EQ(reason(bad_side), "1");
  NewOrder bad_tif = Buy(1, 1, 10, 1);
  bad_tif.tif = TimeInForce{2};
  EXPECT_EQ(reason(bad_tif), "1");
  EXPECT_THAT(market.Book(kOptions), IsEmpty());

  EXPECT_EQ(reason(Buy(1, 1, 10, 10'000)), "OrderAck");
  EXPECT_EQ(reason(Buy(1, 1, 10, 1)), "8");
  EXPECT_EQ(reason(Buy(2, kFutureId, 100, 1)), "OrderAck");
}

TEST(Exchange, OnlyQuotersMayQuote) {
  TestMarket market;
  const ConnectionId anna = market.LogOn(kAnna);
  const ConnectionId carla = market.LogOn(kCarla);
  market.Take(anna);
  market.Take(carla);
  market.SendQuotes(carla, {Quote(1, 100, 5, 110, 5)});
  EXPECT_THAT(market.Take(carla),
              ElementsAre("Reject request_seq=2 reason=11"));
  // Not even a quoter may quote the future.
  market.SendQuotes(anna, {Quote(kFutureId, 100, 5, 150, 5)});
  EXPECT_THAT(market.Take(anna), ElementsAre("Reject request_seq=2 reason=4"));
  market.Send(anna, DeleteAllQuotes{.product = Product::kFuture});
  EXPECT_THAT(market.Take(anna), ElementsAre("Reject request_seq=3 reason=11"));
  EXPECT_THAT(market.Book(kOptions), IsEmpty());
}

TEST(Exchange, QuoteReplacesOldQuote) {
  TestMarket market;
  const ConnectionId anna = market.LogOn(kAnna);
  const ConnectionId ben = market.LogOn(kBen);
  market.SendQuotes(ben, {Quote(1, 90, 1, 130, 1)});
  market.SendQuotes(anna, {Quote(1, 100, 5, 110, 5), Quote(2, 50, 5, 60, 5)});
  market.SendQuotes(anna, {Quote(1, 90, 5, 120, 5)});
  EXPECT_THAT(market.Book(kOptions),
              ElementsAre("1 bid 90x1 #1", "1 bid 90x5 #7", "1 ask 120x5 #8",
                          "1 ask 130x1 #2", "2 bid 50x5 #5", "2 ask 60x5 #6"));
  // A side that is not selected stays, a quantity of 0 deletes.
  market.SendQuotes(anna, {AskOnly(1, 140, 2), BidOnly(2, 0, 0)});
  EXPECT_THAT(market.Book(kOptions),
              ElementsAre("1 bid 90x1 #1", "1 bid 90x5 #7", "1 ask 130x1 #2",
                          "1 ask 140x2 #9", "2 ask 60x5 #6"));
}

TEST(Exchange, QuoteKeepsPriorityOnlyWhenNotLarger) {
  TestMarket market;
  const ConnectionId anna = market.LogOn(kAnna);
  const ConnectionId ben = market.LogOn(kBen);
  market.SendQuotes(anna, {BidOnly(1, 100, 5)});
  market.SendQuotes(ben, {BidOnly(1, 100, 5)});
  market.Take(anna);

  market.SendQuotes(anna, {BidOnly(1, 100, 5)});
  EXPECT_THAT(market.Take(anna),
              ElementsAre("MassQuoteAck first_order_id=0 request_seq=3 "
                          "entry_count=1 status=2"));
  market.SendQuotes(anna, {BidOnly(1, 100, 3)});
  EXPECT_THAT(market.Book(kOptions),
              ElementsAre("1 bid 100x3 #1", "1 bid 100x5 #2"));

  // After a trade the open quantity counts, not the original one.
  market.EnterOrder(kSniper, Sell(0, 1, 100, 1, kIoc));
  market.SendQuotes(anna, {BidOnly(1, 100, 2)});
  EXPECT_THAT(market.Book(kOptions),
              ElementsAre("1 bid 100x2 #1", "1 bid 100x5 #2"));
  market.Take(anna);
  market.SendQuotes(anna, {BidOnly(1, 100, 3)});
  EXPECT_THAT(market.Take(anna),
              ElementsAre("MassQuoteAck first_order_id=4 request_seq=6 "
                          "entry_count=1 status=1"));
  EXPECT_THAT(market.Book(kOptions),
              ElementsAre("1 bid 100x5 #2", "1 bid 100x3 #4"));
}

TEST(Exchange, CrossingQuoteSideIsRejectedAndEmpty) {
  TestMarket market;
  const ConnectionId anna = market.LogOn(kAnna);
  const ConnectionId ben = market.LogOn(kBen);
  market.SendQuotes(anna, {Quote(1, 100, 5, 110, 5)});
  market.SendQuotes(ben, {Quote(1, 80, 5, 120, 5)});
  market.Take(ben);

  // The bid would trade with Anna's ask. The ask is fine.
  market.SendQuotes(ben, {Quote(1, 110, 5, 130, 5)});
  EXPECT_THAT(market.Take(ben),
              ElementsAre("MassQuoteAck first_order_id=5 request_seq=3 "
                          "entry_count=1 status=20"));
  EXPECT_THAT(
      market.Book(kOptions),
      ElementsAre("1 bid 100x5 #1", "1 ask 110x5 #2", "1 ask 130x5 #5"));

  // Both old sides leave before the new bid enters. If only the bid had left,
  // it would cross Anna's own old ask.
  market.SendQuotes(anna, {Quote(1, 120, 5, 140, 5)});
  EXPECT_THAT(
      market.Book(kOptions),
      ElementsAre("1 bid 120x5 #6", "1 ask 130x5 #5", "1 ask 140x5 #7"));
}

TEST(Exchange, MalformedMassQuoteLeavesOldQuotes) {
  ExchangeConfig config = SmallExchange();
  config.max_quote_entries = 3;
  TestMarket market(config);
  const ConnectionId anna = market.LogOn(kAnna);
  const QuoteEntry good = Quote(1, 100, 5, 110, 5);
  market.SendQuotes(anna, {good});
  market.Take(anna);
  const std::vector<std::string> before = market.Book(kOptions);

  const auto reject = [&](const std::vector<QuoteEntry>& entries) {
    market.SendQuotes(anna, entries);
    EXPECT_EQ(market.Book(kOptions), before);
    const std::vector<std::string> answer = market.Take(anna);
    return answer.empty() ? "" : answer[0].substr(answer[0].find("reason"));
  };
  const QuoteEntry other = Quote(2, 50, 1, 60, 1);
  EXPECT_EQ(reject({}), "reason=1");
  EXPECT_EQ(
      reject({other, good, Quote(3, 50, 1, 60, 1), Quote(4, 50, 1, 60, 1)}),
      "reason=1");
  EXPECT_EQ(reject({other, Quote(5, 50, 1, 60, 1)}), "reason=4");
  EXPECT_EQ(reject({other, Quote(kFutureId, 50, 1, 100, 1)}), "reason=4");
  EXPECT_EQ(reject({other, Quote(3, 50, 1, 60, 1), other}), "reason=1");
  EXPECT_EQ(reject({other, QuoteEntry{.instrument = 1}}), "reason=1");
  // Two entries announced, one sent.
  MassQuote short_message{.header = HeaderFor<MassQuote>(9, 0, 44),
                          .entry_count = 2};
  std::vector<std::byte> bytes(44);
  std::memcpy(bytes.data(), &short_message, sizeof(short_message));
  market.SendBytes(anna, bytes);
  EXPECT_THAT(market.Take(anna), ElementsAre("Reject request_seq=9 reason=1"));
  // The future has no quotes.
  const MassQuote future{.header = HeaderFor<MassQuote>(10, 0, 44),
                         .product = Product::kFuture,
                         .entry_count = 1};
  std::memcpy(bytes.data(), &future, sizeof(future));
  market.SendBytes(anna, bytes);
  EXPECT_THAT(market.Take(anna),
              ElementsAre("Reject request_seq=10 reason=11"));
  EXPECT_EQ(market.Book(kOptions), before);
}

TEST(Exchange, BadQuoteSideIsRejectedAlone) {
  TestMarket market;
  const ConnectionId anna = market.LogOn(kAnna);
  const QuoteEntry good = Quote(1, 100, 5, 110, 5);
  const auto status = [&](const QuoteEntry& entry) {
    market.SendQuotes(anna, {good});
    market.Take(anna);
    market.SendQuotes(anna, {entry});
    const std::vector<std::string> answer = market.Take(anna);
    return answer.at(0).substr(answer.at(0).find("status"));
  };
  EXPECT_EQ(status(Quote(1, 95, 5, 110, 5)), "status=37");  // bid bad, ask kept
  EXPECT_THAT(market.Book(kOptions), ElementsAre("1 ask 110x5 #2"));
  EXPECT_EQ(status(Quote(1, 100, 5, 115, 5)), "status=82");  // the reverse
  EXPECT_EQ(status(Quote(1, 100, -1, 120, 10'001)), "status=85");
  EXPECT_THAT(market.Book(kOptions), IsEmpty());
  // A bid at its own ask is an error of both.
  EXPECT_EQ(status(Quote(1, 110, 5, 110, 5)), "status=85");
  EXPECT_THAT(market.Book(kOptions), IsEmpty());
  // The prices of a deleted side do not matter.
  EXPECT_EQ(status(Quote(1, 990, 0, 110, 5)), "status=35");
  EXPECT_EQ(status(Quote(1, 0, 0, 0, 0)), "status=51");
}

TEST(Exchange, DeleteAllRemovesEveryQuote) {
  TestMarket market;
  const ConnectionId anna = market.LogOn(kAnna);
  const ConnectionId ben = market.LogOn(kBen);
  market.SendQuotes(anna, {Quote(1, 100, 5, 110, 5), BidOnly(3, 50, 5)});
  market.SendQuotes(ben, {BidOnly(1, 100, 5)});
  market.Send(anna, Buy(1, 2, 70, 5));  // an order is not a quote
  market.Take(anna);
  market.Send(anna, DeleteAllQuotes{});
  EXPECT_THAT(market.Take(anna), ElementsAre("Ack request_seq=4 count=3"));
  EXPECT_THAT(market.Book(kOptions),
              ElementsAre("1 bid 100x5 #4", "2 bid 70x5 #5"));
  market.Send(anna, DeleteAllQuotes{});
  EXPECT_THAT(market.Take(anna), ElementsAre("Ack request_seq=5 count=0"));
}

TEST(Exchange, ThrottleIsASlidingWindow) {
  ExchangeConfig config = SmallExchange();
  config.participants[kAnna].message_limit = 3;
  config.throttle_window = 100;
  TestMarket market(config);
  market.AdvanceTo(1'000);
  const ConnectionId anna = market.LogOn(kAnna);
  market.Take(anna);
  // Answers "Ack" or "Reject" at the given time.
  const auto send_at = [&](TimeNs time) {
    market.AdvanceTo(time);
    market.Send(anna, DeleteAllQuotes{});
    const std::string answer = market.Take(anna).at(0);
    return answer.substr(0, answer.find(' '));
  };
  EXPECT_EQ(send_at(1'000), "Ack");
  EXPECT_EQ(send_at(1'060), "Ack");
  EXPECT_EQ(send_at(1'060), "Ack");
  EXPECT_EQ(send_at(1'099), "Reject");
  // The request of time 1,000 counts until just before 1,100.
  EXPECT_EQ(send_at(1'100), "Ack");
  // A counter that starts again every 100 would accept these.
  EXPECT_EQ(send_at(1'101), "Reject");
  EXPECT_EQ(send_at(1'159), "Reject");
  EXPECT_EQ(send_at(1'160), "Ack");
  EXPECT_EQ(send_at(1'160), "Ack");
  EXPECT_EQ(send_at(1'160), "Reject");
}

TEST(Exchange, RequestsCountEvenIfRejectedLater) {
  ExchangeConfig config = SmallExchange();
  config.participants[kAnna].message_limit = 2;
  TestMarket market(config);
  const ConnectionId anna = market.LogOn(kAnna);
  market.Take(anna);
  market.Send(anna, Heartbeat{});  // free
  market.Send(anna, Buy(1, 1, 15, 1));
  market.Send(anna, Buy(1, 1, 15, 1));
  market.Send(anna, Buy(1, 1, 10, 1));
  EXPECT_THAT(market.Take(anna), ElementsAre("Reject request_seq=3 reason=5",
                                             "Reject request_seq=4 reason=5",
                                             "Reject request_seq=5 reason=3"));
}

TEST(Exchange, MalformedRequestsCount) {
  ExchangeConfig config = SmallExchange();
  config.participants[kAnna].message_limit = 2;
  TestMarket market(config);
  const ConnectionId anna = market.LogOn(kAnna);
  market.Take(anna);
  // Both are longer than their type. A right heartbeat would be free.
  std::vector<std::byte> bytes(24);
  const auto send = [&](const MessageHeader& header) {
    std::memcpy(bytes.data(), &header, sizeof(header));
    market.SendBytes(anna, bytes);
  };
  send(HeaderFor<Heartbeat>(2, 0, 24));
  send(HeaderFor<SetProtection>(3, 0, 24));
  send(HeaderFor<Heartbeat>(4, 0, 24));
  EXPECT_THAT(market.Take(anna), ElementsAre("Reject request_seq=2 reason=1",
                                             "Reject request_seq=3 reason=1",
                                             "Reject request_seq=4 reason=3"));
}

TEST(Exchange, LimitsTradersInTheProcess) {
  TestMarket market;
  const ConnectionId anna = market.LogOn(kAnna);
  market.SendQuotes(anna, {BidOnly(1, 100, 5)});
  for (int i = 0; i < 3; ++i)
    market.EnterOrder(kSniper, Sell(0, 1, 100, 1, kIoc));
  EXPECT_THAT(market.Book(kOptions), ElementsAre("1 bid 100x3 #1"));
  market.Advance(kSecond);
  market.EnterOrder(kSniper, Sell(0, 1, 100, 1, kIoc));
  EXPECT_THAT(market.Book(kOptions), ElementsAre("1 bid 100x2 #1"));
}

TEST(Exchange, DisconnectsAfterRepeatedRejects) {
  ExchangeConfig config = SmallExchange();
  config.participants[kAnna].message_limit = 1;
  config.throttle_window = 100;
  config.reject_limit = 3;
  TestMarket market(config);
  const ConnectionId anna = market.LogOn(kAnna);
  const auto send = [&](int count) {
    for (int i = 0; i < count; ++i) market.Send(anna, DeleteAllQuotes{});
  };
  send(3);  // one accepted, two rejected
  market.Advance(100);
  send(3);  // the accepted one starts the count again
  EXPECT_TRUE(market.IsOpen(anna));
  market.Take(anna);
  market.Send(anna, Heartbeat{});  // does not start it again
  send(1);
  EXPECT_FALSE(market.IsOpen(anna));
  EXPECT_THAT(market.Take(anna), ElementsAre("Reject request_seq=9 reason=3"));
}

ExchangeConfig WithDeferral(TimeNs deferral) {
  ExchangeConfig config = SmallExchange();
  config.deferral = deferral;
  return config;
}

TEST(Exchange, DefersAggressiveOrdersOnce) {
  TestMarket market(WithDeferral(1'000));
  const ConnectionId anna = market.LogOn(kAnna);
  const ConnectionId ben = market.LogOn(kBen);
  market.SendQuotes(anna, {Quote(1, 100, 5, 110, 5)});
  market.Take(anna);
  market.Take(ben);

  market.Send(ben, Sell(1, 1, 100, 2, kIoc));
  market.Send(ben, Sell(2, 1, 120, 2));  // cannot trade, so it does not wait
  market.Send(ben, Buy(3, 1, 110, 9));
  EXPECT_THAT(
      market.Take(ben),
      ElementsAre(
          "OrderAck client_order_id=1 order_id=0 request_seq=2 status=1",
          "OrderAck client_order_id=2 order_id=3 request_seq=3 status=0",
          "OrderAck client_order_id=3 order_id=0 request_seq=4 "
          "status=1"));
  // Anna withdraws her bid in time, but not her ask.
  market.Advance(500);
  market.SendQuotes(anna, {BidOnly(1, 0, 0)});
  market.Advance(499);
  EXPECT_THAT(market.Take(ben), IsEmpty());
  market.Advance(1);
  EXPECT_THAT(
      market.Take(ben),
      ElementsAre(
          "OrderAck client_order_id=1 order_id=4 request_seq=2 status=0",
          "OrderDone client_order_id=1 unfilled_qty=2 reason=1",
          "OrderAck client_order_id=3 order_id=5 request_seq=4 status=0",
          "Fill order_id=5 client_order_id=3 trade_id=1 price=110 "
          "qty=5 leaves_qty=4 instrument=1 side=0 is_quote=0"));
  EXPECT_THAT(market.Book(kOptions),
              ElementsAre("1 bid 110x4 #5", "1 ask 120x2 #3"));
}

TEST(Exchange, AcceptsEachClientOrderIdOnce) {
  TestMarket market(WithDeferral(1'000));
  market.EnterQuotes(kQuoter, {AskOnly(1, 100, 5)});
  ConnectionId anna = market.LogOn(kAnna);
  market.Send(anna, Buy(1, 1, 100, 1, kIoc));  // deferred
  market.Send(anna, Buy(2, 1, 50, 1));
  market.Advance(1'000);
  market.Take(anna);
  // The release of order 1 must not make number 2 valid again.
  market.Send(anna, Buy(2, 1, 50, 1));
  EXPECT_THAT(market.Take(anna), ElementsAre("Reject request_seq=4 reason=8"));
  market.Disconnect(anna);
  anna = market.LogOn(kAnna);
  market.Take(anna);
  market.Send(anna, Buy(2, 1, 50, 1));
  EXPECT_THAT(market.Take(anna), ElementsAre("Reject request_seq=2 reason=8"));
}

TEST(Exchange, DefersOnlyOptions) {
  TestMarket market(WithDeferral(1'000));
  const ConnectionId ben = market.LogOn(kBen);
  market.MoveFuture(10'025);
  market.Take(ben);
  market.Send(ben, Buy(1, kFutureId, 10'050, 1, kIoc));
  EXPECT_THAT(market.Take(ben), SizeIs(2));
}

TEST(Exchange, DeferredOrderNeedsRoomAtItsRelease) {
  ExchangeConfig config = WithDeferral(1'000);
  config.max_resting_orders = 2;
  config.max_deferred_orders = 1;
  TestMarket market(config);
  const ConnectionId anna = market.LogOn(kAnna);
  const ConnectionId ben = market.LogOn(kBen);
  market.SendQuotes(anna, {Quote(1, 100, 1, 110, 1)});
  market.Take(ben);
  market.Send(ben, Buy(1, 1, 110, 2));
  market.Send(ben, Buy(2, 1, 110, 2));
  market.Advance(1'000);
  EXPECT_THAT(
      market.Take(ben),
      ElementsAre(
          "OrderAck client_order_id=1 order_id=0 request_seq=2 status=1",
          "Reject request_seq=3 reason=9", "Reject request_seq=2 reason=9"));
}

TEST(Exchange, DisconnectDropsDeferredOrders) {
  TestMarket market(WithDeferral(1'000));
  const ConnectionId anna = market.LogOn(kAnna);
  const ConnectionId ben = market.LogOn(kBen);
  const ConnectionId carla = market.LogOn(kCarla);
  market.SendQuotes(anna, {BidOnly(1, 100, 5)});
  market.Send(carla, Sell(1, 1, 100, 1, kIoc));
  market.Send(ben, Sell(1, 1, 100, 2, kIoc));
  market.Send(carla, Sell(2, 1, 100, 1, kIoc));
  market.Disconnect(ben);
  market.LogOn(kBen);  // a new session does not bring them back
  market.Advance(1'000);
  EXPECT_THAT(market.Book(kOptions), ElementsAre("1 bid 100x3 #1"));
}

TEST(Exchange, ProtectionDeletesQuotes) {
  TestMarket market;
  const ConnectionId anna = market.LogOn(kAnna);
  const ConnectionId ben = market.LogOn(kBen);
  market.Send(anna, SetProtection{.window_ns = 1'000, .volume_limit = 10});
  market.SendQuotes(anna, {BidOnly(1, 100, 50), BidOnly(2, 100, 50)});
  market.Send(anna, Buy(1, 3, 100, 50));  // an order, which does not count
  market.SendQuotes(ben, {BidOnly(1, 90, 1)});
  market.Take(anna);

  const auto sell = [&](InstrumentId option, Qty qty) {
    market.Send(ben, Sell(static_cast<ClientOrderId>(market.now()) + 1, option,
                          100, qty, kIoc));
    market.Advance(1);
  };
  sell(1, 6);
  market.Advance(998);
  sell(3, 30);
  sell(2, 6);  // 1,000 after the first: that one has left the window
  sell(2, 4);  // 10 in the window, not above the limit
  EXPECT_THAT(market.Take(anna), SizeIs(4));
  sell(1, 1);
  EXPECT_THAT(market.Take(anna),
              ElementsAre("Fill order_id=1 client_order_id=0 trade_id=5 "
                          "price=100 qty=1 leaves_qty=43 instrument=1 side=0 "
                          "is_quote=1",
                          "QuotesDeleted count=2 product=2 reason=1"));
  EXPECT_THAT(market.Book(kOptions),
              ElementsAre("1 bid 90x1 #4", "3 bid 100x20 #3"));

  market.SendQuotes(anna, {BidOnly(1, 100, 50)});
  market.Send(anna, ReactivateQuotes{});
  market.SendQuotes(anna, {BidOnly(1, 100, 50)});
  EXPECT_THAT(
      market.Take(anna),
      ElementsAre("Reject request_seq=5 reason=7", "Ack request_seq=6 count=0",
                  "MassQuoteAck first_order_id=10 request_seq=7 "
                  "entry_count=1 status=1"));
  // The count has started again.
  sell(1, 10);
  EXPECT_THAT(market.Take(anna), SizeIs(1));
  // Without protection, nothing is deleted.
  market.Send(anna, SetProtection{.window_ns = 0, .volume_limit = 10});
  sell(1, 40);
  EXPECT_THAT(market.Take(anna), SizeIs(2));
}

TEST(Exchange, ProtectionActsAfterTheOrder) {
  TestMarket market;
  const ConnectionId anna = market.LogOn(kAnna);
  const ConnectionId ben = market.LogOn(kBen);
  const ConnectionId carla = market.LogOn(kCarla);
  market.Send(anna, SetProtection{.window_ns = 1'000, .volume_limit = 1});
  market.SendQuotes(anna, {Quote(1, 100, 5, 200, 5), BidOnly(2, 100, 5)});
  market.SendQuotes(ben, {BidOnly(1, 90, 5)});
  market.Take(carla);
  // The order trades to its end, although the first trade is over the limit.
  market.Send(carla, Sell(1, 1, 90, 12));
  EXPECT_THAT(market.Take(carla), SizeIs(3));
  EXPECT_THAT(market.Book(kOptions), ElementsAre("1 ask 90x2 #5"));
}

TEST(Exchange, PreventsSelfTrade) {
  TestMarket market;
  const ConnectionId anna = market.LogOn(kAnna);
  const ConnectionId ben = market.LogOn(kBen);
  market.SendQuotes(ben, {AskOnly(1, 100, 5)});
  market.SendQuotes(anna, {AskOnly(1, 110, 5)});
  market.Take(anna);
  market.Send(anna, Buy(1, 1, 120, 20));
  EXPECT_THAT(
      market.Take(anna),
      ElementsAre(
          "OrderAck client_order_id=1 order_id=3 request_seq=3 status=0",
          "Fill order_id=3 client_order_id=1 trade_id=1 price=100 "
          "qty=5 leaves_qty=15 instrument=1 side=0 is_quote=0",
          "OrderDone client_order_id=1 unfilled_qty=15 reason=2"));
  EXPECT_THAT(market.Book(kOptions), ElementsAre("1 ask 110x5 #2"));
}

TEST(Exchange, DisconnectDeletesEverything) {
  TestMarket market;
  const ConnectionId anna = market.LogOn(kAnna);
  const ConnectionId ben = market.LogOn(kBen);
  market.MoveFuture(10'025);
  market.SendQuotes(anna, {Quote(1, 100, 5, 110, 5)});
  market.Send(anna, Buy(1, 2, 70, 5));
  market.Send(anna, Buy(2, kFutureId, 9'950, 5));
  market.Send(ben, Buy(1, 2, 70, 1));
  market.Disconnect(anna);
  EXPECT_THAT(market.Book(kOptions), ElementsAre("2 bid 70x1 #7"));
  EXPECT_THAT(market.Book(Product::kFuture),
              ElementsAre("0 bid 10000x100 #1", "0 ask 10050x100 #2"));

  // A second logon ends the first connection.
  const ConnectionId second = market.LogOn(kBen);
  EXPECT_FALSE(market.IsOpen(ben));
  EXPECT_TRUE(market.IsOpen(second));
  EXPECT_THAT(market.Book(kOptions), IsEmpty());
}

TEST(Exchange, DisconnectClearsProtection) {
  TestMarket market;
  ConnectionId anna = market.LogOn(kAnna);
  const auto trade = [&] {
    market.SendQuotes(anna, {BidOnly(1, 100, 5)});
    market.EnterOrder(kSniper, Sell(0, 1, 100, 2, kIoc));
  };
  market.Send(anna, SetProtection{.window_ns = 1'000, .volume_limit = 1});
  trade();
  EXPECT_THAT(market.Book(kOptions), IsEmpty());
  market.Disconnect(anna);
  anna = market.LogOn(kAnna);
  trade();
  EXPECT_THAT(market.Book(kOptions), SizeIs(1));
}

TEST(Exchange, ResponsesPrecedeFeed) {
  TestMarket market;
  const ConnectionId anna = market.LogOn(kAnna);
  const ConnectionId ben = market.LogOn(kBen);
  market.Send(anna, SetProtection{.window_ns = 1'000, .volume_limit = 1});
  market.SendQuotes(anna, {Quote(1, 100, 5, 110, 5)});
  market.TakeEvents();
  market.Send(ben, Sell(1, 1, 100, 2, kIoc));
  EXPECT_THAT(
      market.TakeEvents(),
      ElementsAre("to 0: Fill order_id=1 client_order_id=0 trade_id=1 "
                  "price=100 qty=2 leaves_qty=3 instrument=1 side=0 is_quote=1",
                  "to 1: OrderAck client_order_id=1 order_id=3 request_seq=2 "
                  "status=0",
                  "to 1: Fill order_id=3 client_order_id=1 trade_id=1 "
                  "price=100 qty=2 leaves_qty=0 instrument=1 side=1 is_quote=0",
                  "packet on 2",
                  "to 0: QuotesDeleted count=2 product=2 reason=1",
                  "packet on 2"));
}

TEST(Exchange, IdsAscend) {
  TestMarket market;
  ConnectionId anna = market.LogOn(kAnna);
  market.MoveFuture(10'025);                            // orders 1 and 2
  market.SendQuotes(anna, {Quote(1, 100, 5, 110, 5)});  // 3 and 4
  market.Send(anna, Buy(1, kFutureId, 9'950, 1));       // 5
  EXPECT_THAT(market.Book(Product::kFuture),
              ElementsAre("0 bid 10000x100 #1", "0 bid 9950x1 #5",
                          "0 ask 10050x100 #2"));
  market.Restart();
  anna = market.LogOn(kAnna);
  market.Take(anna);
  // 2^40 + 1 = 1099511627777
  market.SendQuotes(anna, {AskOnly(1, 110, 5)});
  EXPECT_THAT(market.Take(anna),
              ElementsAre("MassQuoteAck first_order_id=1099511627777 "
                          "request_seq=2 entry_count=1 status=16"));
  market.EnterOrder(kSniper, Buy(0, 1, 110, 1, kIoc));
  EXPECT_THAT(market.Take(anna),
              ElementsAre("Fill order_id=1099511627777 client_order_id=0 "
                          "trade_id=1099511627777 price=110 qty=1 leaves_qty=4 "
                          "instrument=1 side=1 is_quote=1"));
}

TEST(Exchange, RestartKeepsFillLog) {
  ExchangeConfig config = SmallExchange();
  config.participants[kAnna].message_limit = 2;
  TestMarket market(config);
  ConnectionId anna = market.LogOn(kAnna);
  market.MoveFuture(10'025);
  market.SendQuotes(anna, {BidOnly(1, 100, 5)});
  market.Send(anna, SetProtection{.window_ns = kSecond, .volume_limit = 1});
  market.EnterOrder(kSniper, Sell(0, 1, 100, 2, kIoc));
  const ConnectionId stranger = market.Open();
  market.Restart();
  EXPECT_FALSE(market.IsOpen(anna));
  EXPECT_THAT(market.Book(kOptions), IsEmpty());
  EXPECT_THAT(market.Book(Product::kFuture), IsEmpty());
  EXPECT_FALSE(market.IsOpen(stranger));

  anna = market.LogOn(kAnna);
  // The session number and the message numbers go on, and the fill comes
  // again. The message window starts empty.
  EXPECT_THAT(
      market.Take(anna),
      ElementsAre("LogonAck throttle_window_ns=1000000000 throttle_limit=2 "
                  "reject_limit=100 epoch=2 max_quote_entries=20 session_id=2 "
                  "resent_fills=1 window_used=0",
                  "Fill order_id=3 client_order_id=0 trade_id=1 price=100 "
                  "qty=2 leaves_qty=3 instrument=1 side=0 is_quote=1"));
  // Protection is off and does not block.
  market.SendQuotes(anna, {BidOnly(1, 100, 5)});
  EXPECT_THAT(market.TakeHeaders(anna),
              ElementsAre(testing::Field(&MessageHeader::seq, 7)));
}

TEST(Exchange, ResumesInAnotherProcess) {
  TestMarket first;
  ConnectionId anna = first.LogOn(kAnna);
  first.SendQuotes(anna, {BidOnly(1, 100, 5)});
  first.EnterOrder(kSniper, Sell(0, 1, 100, 2, kIoc));
  const std::vector<std::string> received = first.Take(anna);

  TestMarket second;
  second.Resume(kAnna, first.exchange().kept(kAnna));
  EXPECT_THAT(second.Book(kOptions), IsEmpty());
  anna = second.LogOn(kAnna);
  const std::vector<std::string> resent = second.Take(anna);
  ASSERT_THAT(resent, SizeIs(2));
  EXPECT_THAT(resent[0], testing::HasSubstr("epoch=2"));
  EXPECT_THAT(resent[0], testing::HasSubstr("session_id=2 resent_fills=1"));
  EXPECT_EQ(resent[1], received.back());
  // IDs do not come twice.
  second.SendQuotes(anna, {BidOnly(1, 100, 5)});
  second.EnterOrder(kSniper, Sell(0, 1, 100, 2, kIoc));
  EXPECT_THAT(second.Take(anna).back(),
              testing::HasSubstr("trade_id=1099511627777 "));
}

TEST(Exchange, FutureAlwaysHasBothSides) {
  TestMarket market;
  const ConnectionId anna = market.LogOn(kAnna);
  constexpr Product kFuture = Product::kFuture;
  market.MoveFuture(10'025);
  EXPECT_THAT(market.Book(kFuture),
              ElementsAre("0 bid 10000x100 #1", "0 ask 10050x100 #2"));
  // A trade takes part of the ask, which is replaced as a whole.
  market.Send(anna, Buy(1, kFutureId, 10'050, 30, kIoc));
  EXPECT_THAT(market.Book(kFuture),
              ElementsAre("0 bid 10000x100 #1", "0 ask 10050x100 #4"));
  // The order takes all 100, and its rest stops at the price of the new ask,
  // which trades with it before it rests.
  market.Take(anna);
  market.Send(anna, Buy(2, kFutureId, 10'050, 130));
  EXPECT_THAT(
      market.Take(anna),
      ElementsAre(
          "OrderAck client_order_id=2 order_id=5 request_seq=3 status=0",
          "Fill order_id=5 client_order_id=2 trade_id=2 price=10050 "
          "qty=100 leaves_qty=30 instrument=0 side=0 is_quote=0",
          "Fill order_id=5 client_order_id=2 trade_id=3 price=10050 "
          "qty=30 leaves_qty=0 instrument=0 side=0 is_quote=0"));
  EXPECT_THAT(market.Book(kFuture),
              ElementsAre("0 bid 10000x100 #1", "0 ask 10050x100 #6"));
  // A move trades with the orders that it crosses, however many there are.
  market.Send(anna, Buy(3, kFutureId, 9'950, 150));
  market.Send(anna, Buy(4, kFutureId, 9'900, 5));
  market.MoveFuture(9'925);
  EXPECT_THAT(market.Book(kFuture),
              ElementsAre("0 bid 9900x5 #8", "0 bid 9900x100 #9",
                          "0 ask 9950x100 #10"));
}

TEST(Exchange, FutureSideWithoutRoomStaysEmpty) {
  ExchangeConfig config = SmallExchange();
  config.max_resting_orders = 1;
  TestMarket market(config);
  market.MoveFuture(10'025);
  EXPECT_THAT(market.Book(Product::kFuture), ElementsAre("0 bid 10000x100 #1"));
  market.MoveFuture(10'075);
  EXPECT_THAT(market.Book(Product::kFuture), ElementsAre("0 bid 10050x100 #3"));
}

TEST(Exchange, RejectsOrdersWithoutRoom) {
  ExchangeConfig config = SmallExchange();
  config.max_resting_orders = 3;
  TestMarket market(config);
  const ConnectionId anna = market.LogOn(kAnna);
  const ConnectionId ben = market.LogOn(kBen);
  market.SendQuotes(ben, {AskOnly(1, 100, 5)});
  market.Take(anna);
  // Three places: one is taken, and the third new side finds none.
  market.SendQuotes(anna, {BidOnly(1, 50, 1), Quote(2, 50, 1, 60, 1)});
  EXPECT_THAT(market.Take(anna),
              ElementsAre("MassQuoteAck first_order_id=2 request_seq=2 "
                          "entry_count=2 status=1,97"));
  // A day order needs a place before it trades. Others need none.
  market.Send(anna, Buy(1, 1, 100, 7));
  market.Send(anna, Buy(1, 1, 100, 7, kIoc));
  EXPECT_THAT(
      market.Take(anna),
      ElementsAre(
          "Reject request_seq=3 reason=9",
          "OrderAck client_order_id=1 order_id=4 request_seq=4 status=0",
          "Fill order_id=4 client_order_id=1 trade_id=1 price=100 "
          "qty=5 leaves_qty=2 instrument=1 side=0 is_quote=0",
          "OrderDone client_order_id=1 unfilled_qty=2 reason=1"));
}

// The exchange's side of a small market whose course a separate model in
// Python has computed: its order IDs, trades and bytes.
TEST(Exchange, WorkedExample) {
  ExchangeConfig config = SmallExchange();
  config.option_count = 6;
  config.participants[kAnna].message_limit = 5;
  config.throttle_window = 100 * kMillisecond;
  TestMarket market(config);
  market.MoveFuture(500'025);
  market.AdvanceTo(12'500);
  const ConnectionId maker = market.LogOn(kAnna);
  const auto quote_all = [&](TimeNs first,
                             const std::array<std::int32_t, 6>& bids) {
    for (std::size_t i = 0; i < 3; ++i) {
      market.AdvanceTo(first + static_cast<TimeNs>(i) * 1'000);
      const auto option = static_cast<InstrumentId>(2 * i + 1);
      const std::int32_t a = bids[2 * i];
      const std::int32_t b = bids[2 * i + 1];
      market.SendQuotes(maker, {Quote(option, a, 10, a + 130, 10),
                                Quote(static_cast<InstrumentId>(option + 1), b,
                                      10, b + 130, 10)});
    }
  };
  quote_all(35'000, {12'880, 7'860, 10'240, 10'220, 7'980, 12'960});
  market.AdvanceTo(50'300'000);
  market.TakeEvents();
  market.MoveFuture(499'025);
  market.AdvanceTo(50'320'500);
  market.Take(maker);
  market.EnterOrder(kSniper, Sell(0, 3, 10'240, 1, kIoc));
  EXPECT_THAT(market.Take(maker),
              ElementsAre("Fill order_id=7 client_order_id=0 trade_id=1 "
                          "price=10240 qty=1 leaves_qty=9 instrument=3 side=0 "
                          "is_quote=1"));
  market.AdvanceTo(50'327'500);
  market.Send(maker, DeleteAllQuotes{});
  EXPECT_THAT(market.Take(maker), ElementsAre("Ack request_seq=5 count=12"));

  quote_all(102'035'000, {12'300, 8'280, 9'740, 10'710, 7'550, 13'530});
  market.AdvanceTo(207'200'000);
  market.MoveFuture(498'525);
  market.AdvanceTo(207'240'500);
  market.Take(maker);
  market.EnterOrder(kSniper, Buy(0, 6, 13'660, 10, kIoc));
  market.EnterOrder(kSniper, Sell(0, 1, 12'300, 10, kIoc));
  EXPECT_THAT(market.Take(maker),
              ElementsAre("Fill order_id=29 client_order_id=0 trade_id=2 "
                          "price=13660 qty=10 leaves_qty=0 instrument=6 side=1 "
                          "is_quote=1",
                          "Fill order_id=18 client_order_id=0 trade_id=3 "
                          "price=12300 qty=10 leaves_qty=0 instrument=1 side=0 "
                          "is_quote=1"));
  market.AdvanceTo(207'263'000);
  market.SendQuotes(maker, {AskOnly(6, 13'660, 10)});
  market.SendQuotes(maker, {BidOnly(1, 12'300, 10)});
  market.AdvanceTo(208'422'500);
  market.Send(maker, DeleteAllQuotes{});
  quote_all(309'265'000, {12'020, 8'490, 9'490, 10'970, 7'350, 13'820});
  market.AdvanceTo(310'000'000);
  EXPECT_EQ(market.exchange().book(Product::kFuture).Digest(),
            0x37574ac0a3915785u);
  EXPECT_EQ(market.exchange().book(kOptions).Digest(), 0x00b3f85e5a1b6557u);
  EXPECT_EQ(market.Book(kOptions).back(), "6 ask 13950x10 #47");
}

// The records of each step, in the order of a journal.
TEST(Exchange, JournalsWhatRequestsCause) {
  TestMarket market;
  market.MoveFuture(1'025);
  EXPECT_THAT(market.TakeRecords(),
              ElementsAre("EpochStarted epoch=1", "PacketSent seq=1"));
  const ConnectionId anna = market.LogOn(kAnna);
  EXPECT_THAT(market.TakeRecords(),
              ElementsAre("ConnectionChange participant=1 is_open=1"));
  market.SendQuotes(anna, {Quote(1, 100, 5, 120, 5), Quote(2, 50, 5, 70, 5)});
  EXPECT_THAT(
      market.TakeRecords(),
      ElementsAre("RequestHandled participant=1 seq=2 window_used=0 "
                  "message_type=3 reject_reason=0 "
                  "rejected_sides=0",
                  "QuoteChange order_id=3 participant=1 price=100 open_qty=5 "
                  "instrument=1 side=0",
                  "QuoteChange order_id=4 participant=1 price=120 open_qty=5 "
                  "instrument=1 side=1",
                  "QuoteChange order_id=5 participant=1 price=50 open_qty=5 "
                  "instrument=2 side=0",
                  "QuoteChange order_id=6 participant=1 price=70 open_qty=5 "
                  "instrument=2 side=1"));

  // One side stays as it is, one shrinks, one crosses, one is deleted.
  market.EnterQuotes(kQuoter, {AskOnly(2, 80, 1)});
  market.SendQuotes(anna, {Quote(1, 100, 5, 120, 2), Quote(2, 80, 5, 90, 0)});
  EXPECT_THAT(
      market.TakeRecords(),
      ElementsAre("RequestHandled participant=1 seq=3 window_used=0 "
                  "message_type=3 reject_reason=0 "
                  "rejected_sides=1",
                  "QuoteChange order_id=4 participant=1 price=120 open_qty=2 "
                  "instrument=1 side=1",
                  "QuoteChange order_id=0 participant=1 price=0 open_qty=0 "
                  "instrument=2 side=0",
                  "QuoteChange order_id=0 participant=1 price=0 open_qty=0 "
                  "instrument=2 side=1"));

  market.Send(anna, SetProtection{.window_ns = 1'000, .volume_limit = 2});
  market.TakeRecords();
  market.EnterOrder(kSniper, Sell(0, 1, 100, 3, kIoc));
  EXPECT_THAT(
      market.TakeRecords(),
      ElementsAre(
          "RequestHandled participant=5 seq=0 window_used=1 "
          "message_type=5 reject_reason=0 "
          "rejected_sides=0",
          "MatchMade trade_id=1 resting_participant=1 incoming_participant=5 "
          "price=100 qty=3 instrument=1 incoming_side=1 resting_is_quote=1",
          "QuoteChange order_id=3 participant=1 price=100 open_qty=2 "
          "instrument=1 side=0",
          "ProtectionActed participant=1 deleted_quotes=2"));

  market.EnterOrder(kSniper, Sell(0, 1, 100, 3, kIoc));
  market.TakeRecords();
  market.EnterOrder(kSniper, Sell(0, 1, 100, 3, kIoc));
  EXPECT_THAT(market.TakeRecords(),
              ElementsAre("RequestHandled participant=5 seq=0 window_used=2 "
                          "message_type=5 reject_reason=3 "
                          "rejected_sides=0"));

  market.Send(anna, Heartbeat{.header = {}});
  market.TakeRecords();
  market.Disconnect(anna);
  EXPECT_THAT(market.TakeRecords(),
              ElementsAre("ConnectionChange participant=1 is_open=0"));
  market.LogOn(kAnna);
  market.TakeRecords();
  market.Restart();
  EXPECT_THAT(market.TakeRecords(),
              ElementsAre("ConnectionChange participant=1 is_open=0",
                          "EpochStarted epoch=2"));
}

}  // namespace
}  // namespace strikeline
