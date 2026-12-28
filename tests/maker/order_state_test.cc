#include "maker/order_state.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <set>
#include <string>
#include <vector>

#include "base/types.h"
#include "protocol/order_messages.h"

namespace strikeline {
namespace {

constexpr InstrumentId kOption = 1;
constexpr Price kOld = Price(100);
constexpr Price kNew = Price(110);

// Plays the exchange for a market maker with two options, and looks at the bid
// of the first.
class Dialogue {
 public:
  Dialogue() { EXPECT_TRUE(state.OnLogonAck({.session_id = 3})); }

  void SendBid(Price price, Qty qty) {
    const std::array entries = {QuoteEntry{.instrument = kOption,
                                           .sides = QuoteEntry::kBidBit,
                                           .bid_price = price,
                                           .bid_qty = qty}};
    state.OnMassQuoteSent(++sent, entries);
  }
  void SendDeleteAll() { state.OnDeleteAllSent(++sent); }
  void SendHedge(Qty qty) {
    hedge_id = state.NextOrderId();
    state.OnHedgeSent(++sent, hedge_id, Side::kAsk, qty);
  }

  // Answers to the first request that has none.
  bool AckQuote(QuoteStatus status, OrderId order_id = 0) {
    const std::array statuses = {
        std::byte{PackStatus(status, QuoteStatus::kNotSelected)}};
    return state.OnMassQuoteAck(
        {.first_order_id = order_id, .request_seq = ++answered}, statuses);
  }
  bool Ack() {
    MessageType type{};
    return state.OnAck({.request_seq = ++answered}, type);
  }
  bool Reject() {
    MessageType type{};
    return state.OnReject(
        {.request_seq = ++answered, .reason = RejectReason::kThrottled}, type);
  }
  bool FillBid(OrderId order_id, Qty qty, Qty leaves, std::uint8_t flags = 0) {
    return state.OnFill({.header = {.flags = flags, .seq = ++received},
                         .order_id = order_id,
                         .price = kOld,
                         .qty = qty,
                         .leaves_qty = leaves,
                         .instrument = kOption,
                         .side = Side::kBid,
                         .is_quote = 1});
  }

  // Like "100x10 -> 110x5, worst 15, position 0".
  [[nodiscard]] std::string Describe() const {
    const auto text = [](const OrderState::Quote& quote) {
      return quote.qty == 0 ? std::string("none")
                            : std::to_string(quote.price.units()) + "x" +
                                  std::to_string(quote.qty);
    };
    return text(state.Acknowledged(kOption, Side::kBid)) + " -> " +
           text(state.Latest(kOption, Side::kBid)) + ", worst " +
           std::to_string(state.WorstCase(kOption, Side::kBid)) +
           ", position " + std::to_string(state.position(kOption));
  }

  OrderState state{2};
  std::uint32_t sent = 1;      // the logon was 1
  std::uint32_t answered = 1;  // requests
  std::uint32_t received = 0;  // messages
  ClientOrderId hedge_id = 0;
};

struct Event {
  const char* name;
  std::function<bool(Dialogue&)> happen;
};

// Every state of a side with every event. "!" means that the event must not
// occur in this state.
TEST(OrderState, TransitionTable) {
  const std::vector<Event> events = {
      {"new", [](Dialogue& d) { return d.AckQuote(QuoteStatus::kNew, 8); }},
      {"kept", [](Dialogue& d) { return d.AckQuote(QuoteStatus::kKept); }},
      {"deleted",
       [](Dialogue& d) { return d.AckQuote(QuoteStatus::kDeleted); }},
      {"would cross",
       [](Dialogue& d) { return d.AckQuote(QuoteStatus::kWouldCross); }},
      {"bad value",
       [](Dialogue& d) { return d.AckQuote(QuoteStatus::kBadValue); }},
      {"no capacity",
       [](Dialogue& d) { return d.AckQuote(QuoteStatus::kNoCapacity); }},
      {"not selected",
       [](Dialogue& d) { return d.AckQuote(QuoteStatus::kNotSelected); }},
      {"ack", [](Dialogue& d) { return d.Ack(); }},
      {"reject", [](Dialogue& d) { return d.Reject(); }},
      {"part filled", [](Dialogue& d) { return d.FillBid(7, 3, 7); }},
      {"filled", [](Dialogue& d) { return d.FillBid(7, 10, 0); }},
      {"unknown filled", [](Dialogue& d) { return d.FillBid(99, 3, 7); }},
      {"resent fill", [](Dialogue& d) { return d.FillBid(7, 3, 7, kResent); }},
      {"quotes deleted",
       [](Dialogue& d) {
         return d.state.OnQuotesDeleted({.product = Product::kOptions});
       }},
      {"disconnected",
       [](Dialogue& d) {
         d.state.OnDisconnected();
         return true;
       }},
  };
  const auto quote = [](Dialogue& d) {
    d.SendBid(kOld, 10);
    ASSERT_TRUE(d.AckQuote(QuoteStatus::kNew, 7));
  };
  struct State {
    const char* name;
    std::function<void(Dialogue&)> prepare;
    std::vector<const char*> expected;  // after each event
  };
  constexpr const char* kNone = "none -> none, worst 0, position 0";
  constexpr const char* kTraded = "! none -> none, worst 3, position 3";
  constexpr const char* kQuote = "! 100x10 -> 100x10, worst 10, position 0";
  const std::vector<State> states = {
      {"empty",
       [](Dialogue&) {},
       {"!", "!", "!", "!", "!", "!", "!", "!", "!",  //
        kTraded, "! none -> none, worst 10, position 10", kTraded, kTraded,
        kNone, kNone}},
      {"empty, a quote in flight",
       [](Dialogue& d) { d.SendBid(kNew, 5); },
       {"110x5 -> 110x5, worst 5, position 0", "!", "!", kNone, kNone, kNone,
        "!", "!", kNone,  //
        "! none -> 110x5, worst 8, position 3",
        "! none -> 110x5, worst 15, position 10",
        "! none -> 110x5, worst 8, position 3",
        "! none -> 110x5, worst 8, position 3",
        "none -> 110x5, worst 5, position 0", kNone}},
      {"a quote",
       quote,
       {kQuote, kQuote, kQuote, kQuote, kQuote, kQuote, kQuote, kQuote,
        kQuote,  //
        "100x7 -> 100x7, worst 10, position 3",
        "none -> none, worst 10, position 10",
        "! 100x10 -> 100x10, worst 13, position 3",
        "! 100x10 -> 100x10, worst 13, position 3", kNone, kNone}},
      {"a quote, another price in flight",
       [&](Dialogue& d) {
         quote(d);
         d.SendBid(kNew, 5);
       },
       {"110x5 -> 110x5, worst 5, position 0", "!", "!", kNone, kNone, kNone,
        "!", "!", "100x10 -> 100x10, worst 10, position 0",  //
        "100x7 -> 110x5, worst 15, position 3",
        "none -> 110x5, worst 15, position 10",
        "! 100x10 -> 110x5, worst 18, position 3",
        "! 100x10 -> 110x5, worst 18, position 3",
        "none -> 110x5, worst 5, position 0", kNone}},
      {"a quote, a smaller quantity in flight",
       [&](Dialogue& d) {
         quote(d);
         d.SendBid(kOld, 5);
       },
       {"100x5 -> 100x5, worst 5, position 0",
        "100x5 -> 100x5, worst 5, position 0", "!", kNone, kNone, kNone, "!",
        "!", "100x10 -> 100x10, worst 10, position 0",  //
        "100x7 -> 100x5, worst 15, position 3",
        "none -> 100x5, worst 15, position 10",
        "! 100x10 -> 100x5, worst 18, position 3",
        "! 100x10 -> 100x5, worst 18, position 3",
        "none -> 100x5, worst 5, position 0", kNone}},
      {"a quote, its deletion in flight",
       [&](Dialogue& d) {
         quote(d);
         d.SendBid(Price(), 0);
       },
       {"!", "!", kNone, kNone, kNone, kNone, "!", "!",
        "100x10 -> 100x10, worst 10, position 0",  //
        "100x7 -> none, worst 10, position 3",
        "none -> none, worst 10, position 10",
        "! 100x10 -> none, worst 13, position 3",
        "! 100x10 -> none, worst 13, position 3", kNone, kNone}},
      {"a quote, Delete All in flight",
       [&](Dialogue& d) {
         quote(d);
         d.SendDeleteAll();
       },
       {"!", "!", "!", "!", "!", "!", "!", kNone,
        "100x10 -> 100x10, worst 10, position 0",  //
        "100x7 -> none, worst 10, position 3",
        "none -> none, worst 10, position 10",
        "! 100x10 -> none, worst 13, position 3",
        "! 100x10 -> none, worst 13, position 3", kNone, kNone}},
      {"a quote, Delete All and a quote in flight",
       [&](Dialogue& d) {
         quote(d);
         d.SendDeleteAll();
         d.SendBid(kNew, 5);
       },
       {"!", "!", "!", "!", "!", "!", "!", "none -> 110x5, worst 5, position 0",
        "100x10 -> 110x5, worst 15, position 0",  //
        "100x7 -> 110x5, worst 15, position 3",
        "none -> 110x5, worst 15, position 10",
        "! 100x10 -> 110x5, worst 18, position 3",
        "! 100x10 -> 110x5, worst 18, position 3",
        "none -> 110x5, worst 5, position 0", kNone}},
  };
  for (const State& state : states) {
    ASSERT_EQ(state.expected.size(), events.size()) << state.name;
    for (std::size_t i = 0; i < events.size(); ++i) {
      Dialogue dialogue;
      state.prepare(dialogue);
      const bool is_possible = events[i].happen(dialogue);
      const std::string result =
          (is_possible ? "" : "! ") + dialogue.Describe();
      // After an answer that must not occur, only the position matters.
      const std::string expected = state.expected[i];
      EXPECT_EQ(expected == "!" ? result.substr(0, 1) : result, expected)
          << state.name << ": " << events[i].name;
    }
  }
}

TEST(OrderState, WorstCaseCountsChangesInFlight) {
  Dialogue d;
  d.SendBid(kOld, 10);
  ASSERT_TRUE(d.AckQuote(QuoteStatus::kNew, 7));
  ASSERT_TRUE(d.FillBid(7, 4, 6));
  d.SendBid(kNew, 5);
  d.SendBid(kOld, 3);
  d.SendDeleteAll();
  d.SendBid(kNew, 2);
  EXPECT_EQ(d.state.WorstCase(kOption, Side::kBid), 4 + 6 + 5 + 3 + 2);
  EXPECT_EQ(d.state.WorstCase(kOption, Side::kAsk), 4);
  // Each of them may be the one that rests.
  EXPECT_TRUE(d.state.MayRest(kOption, Side::kBid, kOld, 6));
  EXPECT_FALSE(d.state.MayRest(kOption, Side::kBid, kOld, 7));
  EXPECT_TRUE(d.state.MayRest(kOption, Side::kBid, kNew, 5));
  EXPECT_FALSE(d.state.MayRest(kOption, Side::kAsk, kNew, 5));
}

TEST(OrderState, CountsEachFillOnce) {
  Dialogue d;
  d.SendBid(kOld, 10);
  ASSERT_TRUE(d.AckQuote(QuoteStatus::kNew, 7));
  ASSERT_TRUE(d.FillBid(7, 4, 6));
  EXPECT_EQ(d.state.last_fill_seq(), 1u);

  d.state.OnDisconnected();
  EXPECT_FALSE(d.state.position_is_certain());
  ASSERT_TRUE(d.state.OnLogonAck({.session_id = 4, .resent_fills = 2}));
  EXPECT_FALSE(d.state.position_is_certain());
  // One that has been counted already, and one that was missed.
  d.received = 0;
  EXPECT_TRUE(d.FillBid(7, 4, 6, kResent));
  EXPECT_EQ(d.state.position(kOption), 4);
  EXPECT_EQ(d.state.repeated_fills(), 1u);
  EXPECT_FALSE(d.state.position_is_certain());
  EXPECT_TRUE(d.FillBid(7, 6, 0, kResent));
  EXPECT_EQ(d.state.position(kOption), 10);
  EXPECT_TRUE(d.state.position_is_certain());
}

TEST(OrderState, NewFillsWaitForTheMissedOnes) {
  Dialogue d;
  d.state.OnDisconnected();
  ASSERT_TRUE(d.state.OnLogonAck({.session_id = 4, .resent_fills = 1}));
  EXPECT_FALSE(d.FillBid(7, 1, 0));
}

// The number of the session rises with each logon, except if the exchange has
// lost its memory.
TEST(OrderState, RefusesAnExchangeThatHasForgottenItsSessions) {
  Dialogue d;
  d.state.OnDisconnected();
  EXPECT_FALSE(d.state.OnLogonAck({.session_id = 1}));
  EXPECT_FALSE(d.state.OnLogonAck({.session_id = 3}));
  EXPECT_TRUE(d.state.OnLogonAck({.session_id = 4}));
}

TEST(OrderState, FollowsTheHedge) {
  Dialogue d;
  const auto fill = [&d](ClientOrderId id, Qty qty) {
    return d.state.OnFill({.header = {.seq = ++d.received},
                           .client_order_id = id,
                           .qty = qty,
                           .instrument = kFutureId,
                           .side = Side::kAsk});
  };
  const auto ack = [&d](ClientOrderId id) {
    return d.state.OnOrderAck(
        {.client_order_id = id, .request_seq = ++d.answered});
  };
  EXPECT_FALSE(d.state.hedge_in_flight());
  // Filled in two parts.
  d.SendHedge(5);
  EXPECT_TRUE(d.state.hedge_in_flight());
  EXPECT_TRUE(ack(d.hedge_id));
  EXPECT_TRUE(fill(d.hedge_id, 2));
  EXPECT_TRUE(d.state.hedge_in_flight());
  EXPECT_TRUE(fill(d.hedge_id, 3));
  EXPECT_FALSE(d.state.hedge_in_flight());
  EXPECT_EQ(d.state.position(kFutureId), -5);
  // The exchange cancels the rest.
  d.SendHedge(5);
  EXPECT_TRUE(ack(d.hedge_id));
  EXPECT_TRUE(fill(d.hedge_id, 1));
  EXPECT_FALSE(
      d.state.OnOrderDone({.client_order_id = d.hedge_id, .unfilled_qty = 5}));
  EXPECT_TRUE(
      d.state.OnOrderDone({.client_order_id = d.hedge_id, .unfilled_qty = 4}));
  EXPECT_FALSE(d.state.hedge_in_flight());
  // Rejected.
  d.SendHedge(5);
  EXPECT_TRUE(d.Reject());
  EXPECT_FALSE(d.state.hedge_in_flight());
  // The connection ends.
  d.SendHedge(5);
  d.state.OnDisconnected();
  EXPECT_FALSE(d.state.hedge_in_flight());

  // Fills and ends of orders that do not exist, or not yet.
  Dialogue other;
  EXPECT_FALSE(other.state.OnOrderDone({.client_order_id = 0}));
  other.SendHedge(5);
  EXPECT_FALSE(other.state.OnFill({.header = {.seq = 1},
                                   .client_order_id = other.hedge_id,
                                   .qty = 1,
                                   .instrument = kFutureId,
                                   .side = Side::kAsk}));
  EXPECT_EQ(other.state.position(kFutureId), -1);
  EXPECT_FALSE(other.state.OnOrderAck(
      {.client_order_id = other.hedge_id + 1, .request_seq = 2}));
}

TEST(OrderState, RefusesImpossibleNewsOfTheHedge) {
  const auto fill = [](const std::function<void(Fill&)>& change) {
    Dialogue d;
    d.SendHedge(5);
    EXPECT_TRUE(d.state.OnOrderAck(
        {.client_order_id = d.hedge_id, .request_seq = ++d.answered}));
    Fill message{.header = {.seq = ++d.received},
                 .client_order_id = d.hedge_id,
                 .qty = 5,
                 .instrument = kFutureId,
                 .side = Side::kAsk};
    change(message);
    return d.state.OnFill(message);
  };
  EXPECT_TRUE(fill([](Fill&) {}));
  EXPECT_FALSE(fill([](Fill& message) { ++message.client_order_id; }));
  EXPECT_FALSE(fill([](Fill& message) { message.instrument = kOption; }));
  EXPECT_FALSE(fill([](Fill& message) { message.side = Side::kBid; }));
  EXPECT_FALSE(fill([](Fill& message) { ++message.qty; }));

  // Other answers than those that a request can have
  Dialogue d;
  d.SendHedge(5);
  EXPECT_FALSE(d.Ack());
  EXPECT_FALSE(d.state.OnOrderAck({.client_order_id = d.hedge_id,
                                   .request_seq = d.answered,
                                   .status = OrderStatus::kDeferred}));
  Dialogue other;
  other.SendBid(kOld, 1);
  EXPECT_FALSE(other.Ack());
  EXPECT_FALSE(other.state.OnOrderAck({.request_seq = other.answered}));
}

TEST(OrderState, IdsNeverRepeat) {
  std::set<ClientOrderId> ids;
  // A process that starts again has forgotten how many orders it has sent, but
  // no two sessions have the same number.
  for (std::uint32_t session = 1; session <= 20; ++session) {
    OrderState state(1);
    ASSERT_TRUE(state.OnLogonAck({.session_id = session}));
    for (int i = 0; i < 100; ++i) {
      const ClientOrderId id = state.NextOrderId();
      // They ascend, as the exchange demands.
      EXPECT_TRUE(ids.empty() || id > *ids.rbegin());
      ids.insert(id);
    }
  }
  EXPECT_EQ(ids.size(), 2'000u);
}

TEST(OrderState, GivesConsecutiveIdsToTheNewSides) {
  Dialogue d;
  constexpr std::uint8_t kBoth = QuoteEntry::kBidBit | QuoteEntry::kAskBit;
  const std::array entries = {QuoteEntry{.instrument = 1,
                                         .sides = kBoth,
                                         .bid_price = kOld,
                                         .bid_qty = 1,
                                         .ask_price = kNew,
                                         .ask_qty = 1},
                              QuoteEntry{.instrument = 2,
                                         .sides = kBoth,
                                         .bid_price = kOld,
                                         .bid_qty = 1,
                                         .ask_price = kNew,
                                         .ask_qty = 1}};
  d.state.OnMassQuoteSent(++d.sent, entries);
  const std::array statuses = {
      std::byte{PackStatus(QuoteStatus::kNew, QuoteStatus::kWouldCross)},
      std::byte{PackStatus(QuoteStatus::kNoCapacity, QuoteStatus::kNew)}};
  ASSERT_TRUE(d.state.OnMassQuoteAck({.first_order_id = 50, .request_seq = 2},
                                     statuses));
  ASSERT_EQ(d.state.rejected_sides().size(), 2u);
  EXPECT_EQ(d.state.rejected_sides()[0].instrument, 1);
  EXPECT_EQ(d.state.rejected_sides()[0].side, Side::kAsk);
  EXPECT_EQ(d.state.rejected_sides()[0].price, kNew);
  EXPECT_EQ(d.state.rejected_sides()[1].instrument, 2);
  EXPECT_EQ(d.state.rejected_sides()[1].side, Side::kBid);
  const auto fill = [&d](OrderId id, InstrumentId instrument, Side side) {
    return d.state.OnFill({.header = {.seq = ++d.received},
                           .order_id = id,
                           .qty = 1,
                           .instrument = instrument,
                           .side = side,
                           .is_quote = 1});
  };
  EXPECT_TRUE(fill(50, 1, Side::kBid));
  EXPECT_TRUE(fill(51, 2, Side::kAsk));
}

TEST(OrderState, RefusesImpossibleMessages) {
  const auto fill = [](Fill message) {
    Dialogue d;
    message.header.seq = 1;
    return d.state.OnFill(message);
  };
  EXPECT_FALSE(fill({.qty = 1, .instrument = 3}));
  EXPECT_FALSE(fill({.qty = 0, .instrument = 1}));
  EXPECT_FALSE(fill({.qty = 1, .instrument = 1, .side = Side{2}}));
  {
    Dialogue d;  // more statuses than entries
    d.SendBid(kOld, 1);
    const std::array statuses = {std::byte{1}, std::byte{1}};
    EXPECT_FALSE(d.state.OnMassQuoteAck({.request_seq = 2}, statuses));
  }
  {
    Dialogue d;  // a status for a side that was not in the request
    d.SendBid(kOld, 1);
    const std::array statuses = {std::byte{0x11}};
    EXPECT_FALSE(d.state.OnMassQuoteAck({.request_seq = 2}, statuses));
  }
  {
    Dialogue d;  // an unknown status
    d.SendBid(kOld, 1);
    const std::array statuses = {std::byte{7}};
    EXPECT_FALSE(d.state.OnMassQuoteAck({.request_seq = 2}, statuses));
  }
  {
    Dialogue d;  // an answer to the second request before the first
    d.SendBid(kOld, 1);
    d.SendDeleteAll();
    ++d.answered;
    EXPECT_FALSE(d.Ack());
  }
  Dialogue d;  // a second logon
  EXPECT_FALSE(d.state.OnLogonAck({.session_id = 4}));
}

TEST(OrderState, KnowsItsRoom) {
  Dialogue d;
  for (std::size_t i = 0; i < OrderState::kMaxQuoteChanges; ++i) {
    EXPECT_TRUE(d.state.HasRoomForChange(kOption, Side::kBid));
    d.SendBid(kOld, 1);
  }
  EXPECT_FALSE(d.state.HasRoomForChange(kOption, Side::kBid));
  EXPECT_TRUE(d.state.HasRoomForChange(kOption, Side::kAsk));
  while (d.state.Room() > 0)
    d.state.OnOtherSent(++d.sent, MessageType::kSetProtection);
  EXPECT_EQ(d.sent, 61u);
  // The last places are for this.
  for (std::size_t i = 0; i < OrderState::kMaxDeletes; ++i) {
    EXPECT_TRUE(d.state.HasRoomToDelete());
    d.SendDeleteAll();
  }
  EXPECT_FALSE(d.state.HasRoomToDelete());
  EXPECT_TRUE(d.state.HasQuotes());
}

}  // namespace
}  // namespace strikeline
