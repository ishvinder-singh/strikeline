#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "base/time.h"
#include "base/types.h"
#include "exchange/exchange_config.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "protocol/order_messages.h"
#include "protocol/wire.h"
#include "tests/exchange/test_market.h"

namespace strikeline {
namespace {

using ::testing::AllOf;
using ::testing::Each;
using ::testing::ElementsAre;
using ::testing::Field;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::SizeIs;

TEST(Session, FirstMessageMustBeLogon) {
  TestMarket market;
  const auto answer = [&](const auto& message) {
    const ConnectionId client = market.Open();
    market.Send(client, message);
    EXPECT_FALSE(market.IsOpen(client));
    return market.Take(client);
  };
  for (int i = 0; i < 2; ++i) {
    EXPECT_THAT(answer(DeleteAllQuotes{}),
                ElementsAre("Reject request_seq=1 reason=2"));
    EXPECT_THAT(answer(Heartbeat{}),
                ElementsAre("Reject request_seq=1 reason=2"));
  }
  const auto refused = ElementsAre("Reject request_seq=1 reason=11");
  EXPECT_THAT(answer(Logon{.participant = kAnna, .version = 2}), refused);
  EXPECT_THAT(answer(Logon{.participant = 6}), refused);
  EXPECT_THAT(answer(Logon{.participant = kQuoter}), refused);
  // This exchange has sent no message with that number, so it must have lost
  // its memory. The client would take new fills for old ones.
  EXPECT_THAT(answer(Logon{.participant = kAnna, .last_fill_seq = 1}), refused);

  // A logon that is too short.
  const ConnectionId client = market.Open();
  const Logon logon{.header = HeaderFor<Logon>(1, 0, 24), .participant = kAnna};
  market.SendBytes(client, AsBytes(logon).first(24));
  EXPECT_THAT(market.Take(client), refused);
  EXPECT_FALSE(market.IsOpen(client));
}

TEST(Session, LogonAckGivesTheLimits) {
  ExchangeConfig config = SmallExchange();
  config.participants[kAnna].message_limit = 7;
  config.throttle_window = 1'000;
  config.reject_limit = 9;
  config.max_quote_entries = 13;
  TestMarket market(config);
  const ConnectionId first = market.LogOn(kAnna);
  market.Send(first, DeleteAllQuotes{});
  market.Advance(1);
  market.Send(first, DeleteAllQuotes{});
  market.Disconnect(first);
  market.Advance(999);
  // The window survives the connection: one request still counts.
  const ConnectionId second = market.LogOn(kAnna);
  EXPECT_THAT(
      market.Take(second),
      ElementsAre("LogonAck throttle_window_ns=1000 throttle_limit=7 "
                  "reject_limit=9 epoch=1 max_quote_entries=13 session_id=2 "
                  "resent_fills=0 window_used=1"));
}

TEST(Session, SecondLogonOnOneConnectionIsRefused) {
  TestMarket market;
  const ConnectionId client = market.LogOn(kAnna);
  market.Take(client);
  market.Send(client, Logon{.participant = kAnna});
  EXPECT_THAT(market.Take(client),
              ElementsAre("Reject request_seq=2 reason=11"));
  EXPECT_FALSE(market.IsOpen(client));
}

TEST(Session, SequenceErrorDisconnects) {
  for (const std::uint32_t wrong : {0u, 1u, 3u}) {  // 2 would be right
    TestMarket market;
    const ConnectionId client = market.LogOn(kAnna);
    market.SetCapacity(client, 1'000);
    market.Take(client);
    market.SendBytes(
        client, AsBytes(Heartbeat{.header = HeaderFor<Heartbeat>(wrong, 0)}));
    EXPECT_THAT(market.Take(client),
                ElementsAre("Reject request_seq=" + std::to_string(wrong) +
                            " reason=10"));
    EXPECT_FALSE(market.IsOpen(client));
  }
  TestMarket market;
  const ConnectionId client = market.Open();
  market.SendBytes(client, AsBytes(Logon{.header = HeaderFor<Logon>(2, 0),
                                         .participant = kAnna}));
  EXPECT_THAT(market.Take(client),
              ElementsAre("Reject request_seq=2 reason=10"));
}

TEST(Session, SequenceIsCheckedBeforeAnythingElse) {
  TestMarket market;
  const ConnectionId client = market.Open();
  market.SendBytes(client,
                   AsBytes(Heartbeat{.header = HeaderFor<Heartbeat>(2, 0)}));
  EXPECT_THAT(market.Take(client),
              ElementsAre("Reject request_seq=2 reason=10"));
}

TEST(Session, NothingAfterADisconnectIsProcessed) {
  TestMarket market;
  const ConnectionId client = market.LogOn(kAnna);
  market.Take(client);
  std::vector<std::byte> bytes;
  for (const std::uint32_t seq : {3u, 2u}) {
    const NewOrder order = [&] {
      NewOrder o = Buy(1, 1, 100, 1);
      o.header = HeaderFor<NewOrder>(seq, 0);
      return o;
    }();
    const auto part = AsBytes(order);
    bytes.insert(bytes.end(), part.begin(), part.end());
  }
  market.SendBytes(client, bytes);
  EXPECT_THAT(market.Take(client), SizeIs(1));
  EXPECT_THAT(market.Book(Product::kOptions), IsEmpty());
}

TEST(Session, FramingErrorDisconnects) {
  TestMarket market;
  const ConnectionId client = market.LogOn(kAnna);
  market.Send(client, Buy(1, 1, 100, 1));
  market.SendBytes(client, AsBytes(MessageHeader{.length = 15}));
  EXPECT_FALSE(market.IsOpen(client));
  EXPECT_THAT(market.Book(Product::kOptions), IsEmpty());
}

TEST(Session, ServerSequenceContinues) {
  TestMarket market;
  const auto numbers = [&](ConnectionId client) {
    std::vector<std::uint32_t> result;
    for (const MessageHeader& header : market.TakeHeaders(client))
      result.push_back(header.seq);
    return result;
  };
  // A client without a participant has no numbers of its own.
  const ConnectionId stranger = market.Open();
  market.Send(stranger, DeleteAllQuotes{});
  EXPECT_THAT(numbers(stranger), ElementsAre(0));
  ConnectionId anna = market.LogOn(kAnna);
  const ConnectionId ben = market.LogOn(kBen);
  market.Send(anna, DeleteAllQuotes{});
  market.Send(anna, DeleteAllQuotes{});
  EXPECT_THAT(numbers(anna), ElementsAre(1, 2, 3));
  EXPECT_THAT(numbers(ben), ElementsAre(1));
  market.Disconnect(anna);
  anna = market.LogOn(kAnna);
  EXPECT_THAT(numbers(anna), ElementsAre(4));
  market.Restart();
  anna = market.LogOn(kAnna);
  EXPECT_THAT(numbers(anna), ElementsAre(5));
}

TEST(Session, ResendsMissedFills) {
  ExchangeConfig config = SmallExchange();
  config.participants[kSniper].message_limit = 0;
  TestMarket market(config);
  ConnectionId anna = market.LogOn(kAnna);         // message 1
  market.SendQuotes(anna, {BidOnly(1, 100, 50)});  // message 2
  const auto sell = [&](Qty qty) {
    market.EnterOrder(kSniper, Sell(0, 1, 100, qty, kIoc));
    market.Advance(1);
  };
  sell(1);  // messages 3 to 5
  sell(2);
  sell(3);
  const std::vector<MessageHeader> original = [&] {
    std::vector<MessageHeader> headers = market.TakeHeaders(anna);
    headers.erase(headers.begin(), headers.begin() + 2);
    return headers;
  }();
  ASSERT_THAT(original, SizeIs(3));

  // The client has processed the first fill only.
  market.Disconnect(anna);
  anna = market.LogOn(kAnna, original[0].seq);
  market.SendQuotes(anna, {BidOnly(1, 100, 50)});
  sell(4);
  EXPECT_THAT(market.Take(anna),
              ElementsAre(HasSubstr("resent_fills=2"), HasSubstr("qty=2"),
                          HasSubstr("qty=3"), HasSubstr("MassQuoteAck"),
                          HasSubstr("qty=4")));

  market.Disconnect(anna);
  anna = market.LogOn(kAnna, original[0].seq);
  const std::vector<MessageHeader> again = market.TakeHeaders(anna);
  ASSERT_THAT(again, SizeIs(4));
  for (std::size_t i = 1; i <= 2; ++i) {
    EXPECT_EQ(again[i].seq, original[i].seq);
    EXPECT_EQ(again[i].send_time_ns, original[i].send_time_ns);
    EXPECT_EQ(original[i].flags, 0);
    EXPECT_EQ(again[i].flags, kResent);
  }
  // A client that has seen everything gets nothing again.
  const std::uint32_t last = again[3].seq;
  market.Disconnect(anna);
  anna = market.LogOn(kAnna, last);
  EXPECT_THAT(market.Take(anna), ElementsAre(HasSubstr("resent_fills=0")));
}

TEST(Session, FillBeforeAckRefersToOldState) {
  TestMarket market;
  const ConnectionId anna = market.LogOn(kAnna);
  market.SendQuotes(anna, {BidOnly(1, 100, 5)});
  market.Take(anna);
  market.EnterOrder(kSniper, Sell(0, 1, 100, 5, kIoc));
  // Anna sent this before she learned of the fill. The order IDs tell her that
  // the fill belongs to the old quote.
  market.SendQuotes(anna, {BidOnly(1, 100, 5)});
  EXPECT_THAT(market.Take(anna),
              ElementsAre("Fill order_id=1 client_order_id=0 trade_id=1 "
                          "price=100 qty=5 leaves_qty=0 instrument=1 side=0 "
                          "is_quote=1",
                          "MassQuoteAck first_order_id=3 request_seq=3 "
                          "entry_count=1 status=1"));
}

TEST(Session, AckGivesOrderIds) {
  TestMarket market;
  const ConnectionId anna = market.LogOn(kAnna);
  market.EnterQuotes(kQuoter, {AskOnly(3, 100, 1)});    // order 1
  market.SendQuotes(anna, {Quote(1, 100, 5, 110, 5)});  // orders 2 and 3
  market.Take(anna);
  market.SendQuotes(anna, {Quote(4, 100, 1, 110, 1),  // new, new
                           Quote(1, 100, 5, 120, 5),  // kept, new
                           Quote(3, 100, 5, 110, 5),  // would cross, new
                           Quote(2, 0, 0, 90, 5)});   // deleted, new
  EXPECT_THAT(market.Take(anna),
              ElementsAre("MassQuoteAck first_order_id=4 request_seq=3 "
                          "entry_count=4 status=17,18,20,19"));
  EXPECT_THAT(market.Book(Product::kOptions),
              ElementsAre("1 bid 100x5 #2", "1 ask 120x5 #6", "2 ask 90x5 #8",
                          "3 ask 100x1 #1", "3 ask 110x5 #7", "4 bid 100x1 #4",
                          "4 ask 110x1 #5"));
}

TEST(Session, OrderResponseSequence) {
  ExchangeConfig config = SmallExchange();
  config.deferral = 100;
  TestMarket market(config);
  const ConnectionId ben = market.LogOn(kBen);
  market.EnterQuotes(kQuoter, {AskOnly(1, 100, 3)});
  market.Take(ben);
  market.Send(ben, Buy(5, 1, 100, 4, kIoc));
  market.Advance(100);
  EXPECT_THAT(
      market.Take(ben),
      ElementsAre(
          "OrderAck client_order_id=5 order_id=0 request_seq=2 status=1",
          "OrderAck client_order_id=5 order_id=2 request_seq=2 status=0",
          "Fill order_id=2 client_order_id=5 trade_id=1 price=100 "
          "qty=3 leaves_qty=1 instrument=1 side=0 is_quote=0",
          "OrderDone client_order_id=5 unfilled_qty=1 reason=1"));
  // No OrderDone if everything is filled or the rest stays.
  market.EnterQuotes(kQuoter, {AskOnly(1, 100, 3)});
  market.Send(ben, Buy(6, 1, 100, 1, kIoc));
  market.Send(ben, Buy(7, 1, 100, 9));
  market.Advance(100);
  EXPECT_THAT(market.Take(ben), SizeIs(6));
  EXPECT_THAT(market.Book(Product::kOptions), ElementsAre("1 bid 100x7 #5"));
}

TEST(Session, HeartbeatTimeout) {
  TestMarket market;
  market.set_client_heartbeats(false);
  const ConnectionId anna = market.LogOn(kAnna);
  const ConnectionId ben = market.LogOn(kBen);
  const ConnectionId stranger = market.Open();
  market.Advance(kSecond - 1);
  EXPECT_EQ(market.heartbeats(anna), 0);
  market.Advance(1);
  EXPECT_EQ(market.heartbeats(anna), 1);
  // Any message to Anna restarts the second.
  market.Advance(kSecond / 2);
  market.Send(anna, DeleteAllQuotes{});
  market.Advance(kSecond - 1);
  EXPECT_EQ(market.heartbeats(anna), 1);
  EXPECT_EQ(market.heartbeats(ben), 2);
  market.Advance(1);
  EXPECT_EQ(market.heartbeats(anna), 2);

  market.AdvanceTo(3 * kSecond - 1);
  EXPECT_TRUE(market.IsOpen(ben));
  EXPECT_TRUE(market.IsOpen(stranger));
  market.AdvanceTo(3 * kSecond);
  EXPECT_FALSE(market.IsOpen(ben));
  EXPECT_FALSE(market.IsOpen(stranger));
  // Anna was heard from at 1.5 s.
  market.AdvanceTo(4 * kSecond + kSecond / 2 - 1);
  EXPECT_TRUE(market.IsOpen(anna));
  market.Advance(1);
  EXPECT_FALSE(market.IsOpen(anna));
}

TEST(Session, LogonMustComeInTime) {
  TestMarket market;
  const ConnectionId slow = market.Open();
  const ConnectionId late = market.Open();
  const Logon logon{.header = HeaderFor<Logon>(1, 0), .participant = kAnna};
  market.Advance(2 * kSecond);
  market.SendBytes(slow, AsBytes(logon).first(1));
  market.Advance(kSecond - 1);
  EXPECT_TRUE(market.IsOpen(slow));
  market.Send(late, Logon{.participant = kBen});
  market.Advance(1);
  // The byte has not bought more time, but the logon has.
  EXPECT_FALSE(market.IsOpen(slow));
  market.Advance(3 * kSecond - 2);
  EXPECT_TRUE(market.IsOpen(late));
  market.Advance(1);
  EXPECT_FALSE(market.IsOpen(late));
}

TEST(Session, SilenceEndsWithAnyByte) {
  TestMarket market;
  market.set_client_heartbeats(false);
  market.Advance(kSecond / 2);
  const ConnectionId anna = market.Open();
  market.Advance(kSecond / 2);
  market.Send(anna, Logon{.participant = kAnna});
  // The exchange counts its own silence from the answer to the logon.
  market.Advance(kSecond - 1);
  EXPECT_EQ(market.heartbeats(anna), 0);
  market.Advance(1);
  EXPECT_EQ(market.heartbeats(anna), 1);

  market.Advance(kSecond);
  const Heartbeat heartbeat{.header = HeaderFor<Heartbeat>(2, 0)};
  market.SendBytes(anna, AsBytes(heartbeat).first(1));
  market.Advance(3 * kSecond - 1);
  EXPECT_TRUE(market.IsOpen(anna));
  market.Advance(1);
  EXPECT_FALSE(market.IsOpen(anna));
}

TEST(Session, NextClientStartsAfresh) {
  TestMarket market;
  const ConnectionId anna = market.LogOn(kAnna);
  const NewOrder order = Buy(1, 1, 100, 1);
  market.SendBytes(anna, AsBytes(order).first(20));  // half a message
  market.Disconnect(anna);
  const ConnectionId ben = market.LogOn(kBen);
  ASSERT_EQ(ben, anna);  // the same number
  market.Take(ben);
  market.Send(ben, DeleteAllQuotes{});
  EXPECT_THAT(market.Take(ben), ElementsAre("Ack request_seq=2 count=0"));
}

TEST(Session, MessagesCarryTheTimeOfTheirEvent) {
  TestMarket market;
  market.AdvanceTo(1'234);
  const ConnectionId anna = market.LogOn(kAnna);
  market.SendQuotes(anna, {BidOnly(1, 100, 5)});
  market.Send(anna, DeleteAllQuotes{});
  EXPECT_THAT(
      market.TakeHeaders(anna),
      AllOf(SizeIs(3), Each(Field(&MessageHeader::send_time_ns, 1'234))));
}

TEST(Session, BoundedOutputBuffer) {
  ExchangeConfig config = SmallExchange();
  config.max_unsent_bytes = 240;  // ten acknowledgements
  TestMarket market(config);
  const ConnectionId anna = market.LogOn(kAnna);
  market.Send(anna, Buy(1, 1, 100, 1));
  market.Take(anna);
  market.SetCapacity(anna, 0);
  for (int i = 0; i < 10; ++i) market.Send(anna, DeleteAllQuotes{});
  EXPECT_TRUE(market.IsOpen(anna));
  // One message is taken in two parts. That makes room for one more.
  market.SetCapacity(anna, 10);
  market.SetCapacity(anna, 14);
  EXPECT_THAT(market.Take(anna), ElementsAre("Ack request_seq=3 count=0"));
  market.Send(anna, DeleteAllQuotes{});
  EXPECT_TRUE(market.IsOpen(anna));
  market.Send(anna, DeleteAllQuotes{});
  EXPECT_FALSE(market.IsOpen(anna));
  // It ends like any other connection.
  EXPECT_THAT(market.Book(Product::kOptions), IsEmpty());
}

TEST(Session, NoFillIsLostInAFullBuffer) {
  ExchangeConfig config = SmallExchange();
  config.max_unsent_bytes = 80;
  TestMarket market(config);
  ConnectionId anna = market.LogOn(kAnna);
  market.EnterQuotes(kQuoter, {AskOnly(1, 100, 1)});
  market.SetCapacity(anna, 0);
  // OrderAck fits (40 bytes), Fill does not (56), OrderDone would (32).
  market.Send(anna, Buy(1, 1, 100, 2, kIoc));
  EXPECT_FALSE(market.IsOpen(anna));

  // The next client on this connection has an empty buffer.
  const ConnectionId ben = market.LogOn(kBen);
  ASSERT_EQ(ben, anna);
  market.Send(ben, DeleteAllQuotes{});
  EXPECT_TRUE(market.IsOpen(ben));
  market.Disconnect(ben);

  anna = market.LogOn(kAnna);
  EXPECT_THAT(market.Take(anna),
              ElementsAre(HasSubstr("resent_fills=1"), HasSubstr("Fill")));
}

TEST(Session, ResendsMoreFillsThanTheBufferHolds) {
  ExchangeConfig config = SmallExchange();
  config.max_unsent_bytes = 1'000;
  config.participants[kSniper].message_limit = 0;
  TestMarket market(config);
  ConnectionId anna = market.LogOn(kAnna);
  constexpr int kFills = 500;  // 28,000 bytes
  market.SendQuotes(anna, {BidOnly(1, 100, 10'000)});
  for (int i = 0; i < kFills; ++i)
    market.EnterOrder(kSniper, Sell(0, 1, 100, 1, kIoc));
  market.Take(anna);
  market.Disconnect(anna);

  anna = market.Open();
  market.SetCapacity(anna, 0);
  market.Send(anna, Logon{.participant = kAnna});
  // While the fills wait, a new request is answered and its quote trades.
  market.SendQuotes(anna, {BidOnly(1, 100, 1)});
  market.EnterOrder(kSniper, Sell(0, 1, 100, 1, kIoc));
  // The client reads 61 bytes at a time, which cuts most messages.
  for (int i = 0; i < 500; ++i) market.SetCapacity(anna, 61);
  EXPECT_TRUE(market.IsOpen(anna));

  const std::vector<MessageHeader> headers = market.TakeHeaders(anna);
  ASSERT_THAT(headers, SizeIs(1 + kFills + 2));
  EXPECT_EQ(headers[0].type, MessageType::kLogonAck);
  for (std::size_t i = 1; i <= kFills; ++i) {
    ASSERT_EQ(headers[i].type, MessageType::kFill);
    ASSERT_EQ(headers[i].flags, kResent);
    ASSERT_EQ(headers[i].seq, i + 2);
  }
  EXPECT_EQ(headers[kFills + 1].type, MessageType::kMassQuoteAck);
  EXPECT_EQ(headers[kFills + 2].type, MessageType::kFill);
  EXPECT_EQ(headers[kFills + 2].flags, 0);
}

}  // namespace
}  // namespace strikeline
