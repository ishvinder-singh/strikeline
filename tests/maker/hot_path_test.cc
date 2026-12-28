#include "maker/hot_path.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <ranges>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "base/time.h"
#include "base/types.h"
#include "book/order_book.h"
#include "feed/feed_handler.h"
#include "journal/records.h"
#include "maker/maker_config.h"
#include "maker/path_messages.h"
#include "protocol/feed_messages.h"
#include "protocol/order_messages.h"
#include "protocol/wire.h"
#include "sim/sim_config.h"
#include "tests/maker/pit.h"
#include "world/world_config.h"

namespace strikeline {
namespace {

using testing::ElementsAre;
using testing::IsEmpty;
using testing::Not;

constexpr int kAllQuotes = 12;
constexpr TimeNs kGrace = 200 * kMicrosecond;

std::vector<TimeNs> TimesOf(const std::vector<Pit::Sent>& sent,
                            MessageType type) {
  std::vector<TimeNs> times;
  for (const Pit::Sent& message : sent)
    if (message.type == type) times.push_back(message.time);
  return times;
}

int CountRecords(const Pit& pit, RecordType type) {
  return static_cast<int>(
      std::ranges::count(pit.records(), type, &Record::type));
}

// Moves the clock until it is so, for at most a second.
void AdvanceUntil(Pit& pit, const std::function<bool()>& is_so) {
  const TimeNs end = pit.now() + kSecond;
  while (!is_so() && pit.now() < end) pit.Advance(10 * kMicrosecond);
  EXPECT_TRUE(is_so());
}

// Until the feed is known to be incomplete. Returns that time.
TimeNs AdvanceUntilBlind(Pit& pit) {
  AdvanceUntil(pit, [&pit] {
    const FeedHandler& feed = pit.maker().feed();
    return feed.state() != FeedState::kInSync || feed.silent();
  });
  return pit.now();
}

// A feed that shows only changes, so that nothing else wakes the market maker.
SimConfig QuietFeed() {
  SimConfig config = SmallPit();
  config.world.heartbeat_interval = kSecond;
  config.world.snapshot_interval_future = 0;
  return config;
}

// Budget

TEST(Budget, DeleteAllIsRepeated) {
  for (const bool sight_returns : {false, true}) {
    SCOPED_TRACE(sight_returns);
    Pit pit;
    pit.Start();
    ASSERT_EQ(pit.resting_quotes(), kAllQuotes);
    pit.TakeSent();
    pit.LoseFeed(true);
    pit.RejectNext(MessageType::kDeleteAllQuotes, 3);
    AdvanceUntil(pit, [&pit] {
      return pit.CountSent(MessageType::kDeleteAllQuotes) > 0;
    });
    if (sight_returns) pit.LoseFeed(false);
    EXPECT_EQ(pit.resting_quotes(), kAllQuotes);
    pit.Advance(10 * kMillisecond);
    const auto times = TimesOf(pit.TakeSent(), MessageType::kDeleteAllQuotes);
    ASSERT_EQ(times.size(), 4u);
    for (std::size_t i = 1; i < times.size(); ++i)
      EXPECT_EQ(times[i] - times[i - 1], kMillisecond);
    EXPECT_EQ(pit.maker().kill_reason(), std::nullopt);
  }
}

// Whatever a policy leaves out for lack of messages follows without another
// event from outside.
TEST(Quoter, WakesWhenBudgetReturns) {
  for (const std::string_view policy : kPolicyNames) {
    SCOPED_TRACE(policy);
    SimConfig config = QuietFeed();
    config.maker.policy = policy;
    config.maker.pace_share = 0;
    Pit pit(config);
    pit.Start();
    for (int i = 0; i < 4; ++i) {
      pit.MoveFuture(i % 2 == 0 ? 1'000 : -1'000);
      pit.Advance(kMillisecond);
    }
    EXPECT_EQ(pit.maker().budget().WhenAvailable(pit.now(), 5) > pit.now(),
              true);
    pit.Advance(300 * kMillisecond);
    EXPECT_EQ(pit.maker().state(), MakerState::kQuoting);
    EXPECT_EQ(pit.resting_quotes(), kAllQuotes);
    // All quotes are good now, so nothing more happens.
    pit.TakeSent();
    pit.Advance(300 * kMillisecond);
    EXPECT_THAT(pit.TakeSent(), IsEmpty());
    for (InstrumentId option = 1; option <= 6; ++option) {
      const double value = pit.maker().prices()[option - std::size_t{1}].value;
      const Order* const bid =
          pit.exchange().FindQuote(kMaker, option, Side::kBid);
      ASSERT_NE(bid, nullptr);
      EXPECT_NEAR(bid->price.units(), value - 60, 30);
    }
  }
}

// The worst quotes must not wait for the others that lose money, and those not
// for quotes that only become better.
TEST(Quoter, LosingQuotesDoNotWaitForOthers) {
  SimConfig config = QuietFeed();
  config.world.throttle_limit = 1'000;
  Pit pit(config);
  pit.Start();
  std::set<std::uint32_t> seen;
  for (const int move : {50, 100, 150, 200, 250, 300, 400, 1'000}) {
    pit.Advance(kMillisecond);
    pit.TakeBatches();
    const std::size_t before = pit.records().size();
    pit.MoveFuture(move);
    const std::vector<int> batches = pit.TakeBatches();
    for (std::size_t i = before; i < pit.records().size(); ++i) {
      if (pit.records()[i].type != RecordType::kPolicyRun) continue;
      const auto run = BodyOf<PolicyRun>(pit.records()[i]);
      if (run.messages < 3) continue;
      seen.insert(run.urgent);
      // Two options per message.
      if (run.urgent <= 2) {
        EXPECT_THAT(batches, ElementsAre(1, 2)) << run.urgent;
      } else if (run.urgent <= 4) {
        EXPECT_THAT(batches, ElementsAre(1, 1, 1)) << run.urgent;
      } else {
        EXPECT_THAT(batches, ElementsAre(1, 2)) << run.urgent;
      }
    }
  }
  EXPECT_GE(seen.size(), 3u);
}

// It loses money, but cannot change before the exchange answers.
TEST(Quoter, AStuckQuoteDoesNotDelayTheOthers) {
  SimConfig config = QuietFeed();
  config.world.throttle_limit = 1'000;
  Pit pit(config);
  pit.Start();
  pit.HoldRequests();
  pit.Advance(kMillisecond);
  // The ask of option 1 now needs one change more than the other quotes.
  pit.Trade(1, Side::kBid, 10);
  for (const int move : {-100, 200, 150}) {
    pit.Advance(kMillisecond);
    pit.MoveFuture(move);
  }
  pit.Advance(kMillisecond);
  pit.TakeBatches();
  pit.MoveFuture(150);
  const auto last = std::ranges::find(pit.records() | std::views::reverse,
                                      RecordType::kPolicyRun, &Record::type);
  const auto run = BodyOf<PolicyRun>(*last);
  EXPECT_EQ(run.urgent, 5u);
  EXPECT_EQ(run.messages, 3u);
  // Two messages replace the four that can change.
  EXPECT_THAT(pit.TakeBatches(), ElementsAre(1, 1, 1));
}

TEST(Quoter, WaitsForTheWholeWindowAndNoLonger) {
  Pit pit(QuietFeed());  // five messages in 100 ms, an allowance of 2 ms
  pit.Start();
  const TimeNs start = pit.now();
  EXPECT_THAT(pit.TakeSent(),
              ElementsAre(Pit::Sent{start, MessageType::kLogon},
                          Pit::Sent{start, MessageType::kMassQuote},
                          Pit::Sent{start, MessageType::kMassQuote},
                          Pit::Sent{start, MessageType::kMassQuote}));
  pit.Advance(kMillisecond);
  pit.MoveFuture(1'000);  // three messages, but only two are left
  pit.Advance(kSecond);
  const TimeNs back = start + 102 * kMillisecond;
  EXPECT_THAT(pit.TakeSent(),
              ElementsAre(Pit::Sent{start + kMillisecond,
                                    MessageType::kDeleteAllQuotes},
                          Pit::Sent{back, MessageType::kMassQuote},
                          Pit::Sent{back, MessageType::kMassQuote},
                          Pit::Sent{back, MessageType::kMassQuote}));
}

// A quote that crosses someone's order would otherwise use up all messages.
TEST(Quoter, WaitsAfterTheExchangeRejectsASide) {
  SimConfig config = QuietFeed();
  config.world.throttle_limit = 1'000;
  Pit pit(config);
  pit.Start();
  pit.EnterOrder(1, Side::kBid, pit.maker().prices()[0].value + 40);
  pit.TakeSent();
  pit.MoveFuture(-200);  // now the ask should be below that bid
  EXPECT_EQ(pit.exchange().FindQuote(kMaker, 1, Side::kAsk), nullptr);
  const TimeNs rejected = pit.now();
  pit.TakeSent();
  pit.Advance(25 * kMillisecond);
  EXPECT_THAT(
      pit.TakeSent(),
      ElementsAre(
          Pit::Sent{rejected + 10 * kMillisecond, MessageType::kMassQuote},
          Pit::Sent{rejected + 20 * kMillisecond, MessageType::kMassQuote}));
}

// Sight

TEST(Quoter, PullsQuotesAfterGrace) {
  Pit pit;
  pit.Start();
  pit.TakeSent();
  pit.LoseFeed(true);
  pit.MoveFuture(100);
  pit.LoseFeed(false);
  // The next heartbeat shows the gap, and a snapshot closes it later.
  const TimeNs blind = AdvanceUntilBlind(pit);
  EXPECT_EQ(pit.maker().feed().state(), FeedState::kGap);
  pit.Trade(1, Side::kBid, 10);  // a reason for a new quote, but not now
  pit.Advance(kGrace - 20 * kMicrosecond);
  EXPECT_EQ(pit.maker().orders().position(1), -10);
  EXPECT_EQ(pit.maker().state(), MakerState::kQuoting);
  EXPECT_THAT(pit.TakeSent(), IsEmpty());
  pit.Advance(20 * kMicrosecond);
  const std::vector<Pit::Sent> sent = pit.TakeSent();
  ASSERT_EQ(sent.size(), 1u);
  EXPECT_EQ(sent[0].type, MessageType::kDeleteAllQuotes);
  EXPECT_LE(sent[0].time, blind + kGrace);
  EXPECT_EQ(pit.resting_quotes(), 0);
  EXPECT_EQ(pit.maker().state(), MakerState::kBlind);

  // Blind for longer than the budget needs to recover.
  pit.LoseFeed(true);
  pit.Advance(500 * kMillisecond);
  EXPECT_THAT(pit.TakeSent(), IsEmpty());
  pit.LoseFeed(false);
  pit.Advance(10 * kMillisecond);
  EXPECT_EQ(pit.resting_quotes(), kAllQuotes);
}

TEST(Quoter, ActsOnceWhileBlindAsConfigured) {
  for (const char* const action : {"keep", "widen"}) {
    SCOPED_TRACE(action);
    SimConfig config = SmallPit();
    config.maker.gap_action = action;
    Pit pit(config);
    pit.Start();
    pit.Advance(200 * kMillisecond);
    pit.TakeSent();
    pit.LoseFeed(true);
    pit.Advance(50 * kMillisecond);
    EXPECT_EQ(pit.maker().state(), MakerState::kQuoting);
    EXPECT_EQ(pit.CountSent(MessageType::kDeleteAllQuotes), 0);
    const bool widens = config.maker.gap_action == "widen";
    EXPECT_EQ(pit.CountSent(MessageType::kMassQuote), widens ? 3 : 0);
    const Order* const bid = pit.exchange().FindQuote(kMaker, 1, Side::kBid);
    ASSERT_NE(bid, nullptr);
    EXPECT_NEAR(pit.maker().prices()[0].value - bid->price.units(),
                widens ? 180 : 60, 10);
  }
}

// The move that nobody sees comes when few messages are left. What there is
// goes into wider quotes.
TEST(Quoter, WidensAlsoWithFewMessages) {
  SimConfig config = SmallPit();
  config.maker.gap_action = "widen";
  Pit pit(config);
  pit.Start();
  ASSERT_EQ(pit.maker().budget().Available(pit.now()), 2u);
  pit.TakeSent();
  pit.LoseFeed(true);
  AdvanceUntilBlind(pit);
  pit.Advance(10 * kMillisecond);
  // The last message is for deleting.
  EXPECT_EQ(pit.CountSent(MessageType::kMassQuote), 1);
}

TEST(Quoter, ShortGapCausesNoDelete) {
  Pit pit;
  pit.Start();
  pit.TakeSent();
  pit.loses_line_a = true;
  pit.holds_line_b = true;
  pit.MoveFuture(50);
  pit.loses_line_a = false;
  pit.MoveFuture(50);  // line A now shows that a packet is missing
  EXPECT_EQ(pit.maker().feed().state(), FeedState::kGap);
  pit.Advance(kGrace / 2);
  pit.ReleaseLineB();
  EXPECT_EQ(pit.maker().feed().state(), FeedState::kInSync);
  pit.Advance(20 * kMillisecond);
  EXPECT_EQ(pit.CountSent(MessageType::kDeleteAllQuotes), 0);
  EXPECT_EQ(pit.resting_quotes(), kAllQuotes);
}

// Conditions for quoting

// Nothing else happens at the time when the curve becomes old.
TEST(Maker, WidensWhenItsCurveIsOld) {
  Pit pit(QuietFeed());
  const auto spread = [&pit] {
    const auto& orders = pit.maker().orders();
    return orders.Acknowledged(1, Side::kAsk).price.units() -
           orders.Acknowledged(1, Side::kBid).price.units();
  };
  pit.Start();
  pit.Advance(200 * kMillisecond);
  const int normal = spread();
  EXPECT_THAT(normal, testing::AllOf(testing::Ge(120), testing::Le(130)));
  const TimeNs end = pit.now() + 300 * kMillisecond;
  pit.GiveSurface(end);
  pit.Advance(300 * kMillisecond - 1);
  EXPECT_EQ(spread(), normal);
  pit.Advance(1);
  EXPECT_THAT(spread(), testing::AllOf(testing::Ge(360), testing::Le(370)));
  EXPECT_EQ(pit.maker().state(), MakerState::kQuoting);
  EXPECT_EQ(pit.resting_quotes(), kAllQuotes);
  pit.Advance(200 * kMillisecond);
  pit.GiveSurface();
  EXPECT_EQ(spread(), normal);
}

TEST(Maker, StartsInAnyOrder) {
  std::array<int, 3> order = {0, 1, 2};
  do {
    Pit pit;
    pit.RestartMaker();
    pit.LoseFeed(true);
    for (const int step : order) {
      pit.Advance(10 * kMillisecond);
      EXPECT_NE(pit.maker().state(), MakerState::kQuoting);
      EXPECT_EQ(pit.CountSent(MessageType::kMassQuote), 0);
      if (step == 0) pit.GiveSurface();
      if (step == 1) pit.Connect();
      if (step == 2) pit.LoseFeed(false);
    }
    pit.Advance(10 * kMillisecond);
    EXPECT_EQ(pit.maker().state(), MakerState::kQuoting);
    EXPECT_EQ(pit.resting_quotes(), kAllQuotes);
  } while (std::ranges::next_permutation(order).found);
}

struct Condition {
  std::string name;
  std::function<void(Pit&)> lose;
  std::function<void(Pit&)> restore;
};

std::vector<Condition> Conditions() {
  return {
      {.name = "online",
       .lose = [](Pit& pit) { pit.Disconnect(); },
       .restore = [](Pit& pit) { pit.Connect(); }},
      {.name = "unblocked",
       .lose =
           [](Pit& pit) {
             // Without a connection, there is no quote to trade with.
             if (!pit.is_connected()) return;
             pit.HoldFrom(MessageType::kReactivateQuotes);
             pit.Trade(1, Side::kBid, 10);
           },
       .restore =
           [](Pit& pit) {
             pit.HoldFrom(std::nullopt);
             pit.ReleaseRequests();
           }},
      {.name = "sight",
       .lose =
           [](Pit& pit) {
             pit.LoseFeed(true);
             AdvanceUntilBlind(pit);
           },
       .restore = [](Pit& pit) { pit.LoseFeed(false); }},
      {.name = "in",
       // With too few messages for new quotes, the policy deletes all. The
       // deletion is still on its way when the next condition is lost.
       .lose =
           [](Pit& pit) {
             pit.HoldRequests();
             pit.MoveFuture(1'000);
           },
       .restore = [](Pit& pit) { pit.Advance(102 * kMillisecond); }},
  };
}

TEST(Maker, ConditionsAreIndependent) {
  SimConfig config = SmallPit();
  config.maker.protection_window = 50 * kMillisecond;
  config.maker.protection_volume = 5;
  config.maker.protection_pause = 10 * kMillisecond;
  config.maker.max_position = 1'000;
  config.world.throttle_limit = 6;  // one more for the protection
  const std::vector<Condition> conditions = Conditions();
  for (const Condition& first : conditions) {
    for (const Condition& second : conditions) {
      if (first.name == second.name) continue;
      for (const bool first_returns_first : {true, false}) {
        SCOPED_TRACE(first.name + ", " + second.name + ", returns first: " +
                     (first_returns_first ? first.name : second.name));
        const Condition& early = first_returns_first ? first : second;
        const Condition& late = first_returns_first ? second : first;
        Pit pit(config);
        pit.Start();
        ASSERT_EQ(pit.resting_quotes(), kAllQuotes);
        first.lose(pit);
        second.lose(pit);
        pit.ReleaseRequests();
        pit.Advance(kGrace);
        EXPECT_NE(pit.maker().state(), MakerState::kQuoting);
        EXPECT_EQ(pit.resting_quotes(), 0);
        pit.TakeSent();
        early.restore(pit);
        // The message budget comes back by itself, and the end of the
        // connection also ends the block.
        const bool late_holds =
            late.name == "in" ||
            (late.name == "unblocked" && early.name == "online");
        if (!late_holds) {
          pit.Advance(200 * kMillisecond);
          EXPECT_NE(pit.maker().state(), MakerState::kQuoting);
          EXPECT_EQ(pit.CountSent(MessageType::kMassQuote), 0);
          EXPECT_EQ(pit.resting_quotes(), 0);
        }
        late.restore(pit);
        pit.Advance(120 * kMillisecond);
        EXPECT_EQ(pit.maker().state(), MakerState::kQuoting);
        EXPECT_EQ(pit.resting_quotes(), kAllQuotes);
        EXPECT_EQ(pit.maker().kill_reason(), std::nullopt);
      }
    }
  }
}

// Those who read the journal cannot know that a new process has begun.
TEST(Maker, WritesItsFirstState) {
  const auto states = [](const Pit& pit) {
    std::vector<MakerState> found;
    for (const Record& record : pit.records()) {
      if (record.type != RecordType::kMakerStateChange) continue;
      const auto change = BodyOf<MakerStateChange>(record);
      found.push_back(static_cast<MakerState>(change.state));
    }
    return found;
  };
  Pit pit;
  EXPECT_THAT(states(pit), ElementsAre(MakerState::kOffline));
  pit.Start();
  EXPECT_EQ(states(pit).back(), MakerState::kQuoting);
  pit.RestartMaker();
  pit.MoveFuture(50);
  EXPECT_EQ(states(pit).back(), MakerState::kOffline);
}

TEST(Maker, RefusesOtherLimitsThanConfigured) {
  const auto kill_reason = [](const std::function<void(LogonAck&)>& change) {
    Pit pit;
    pit.HoldFrom(MessageType::kLogon);
    pit.Connect();
    LogonAck ack{.throttle_window_ns = 100 * kMillisecond,
                 .throttle_limit = 5,
                 .max_quote_entries = 2,
                 .session_id = 1};
    change(ack);
    pit.Receive(ack);
    return pit.maker().kill_reason();
  };
  EXPECT_EQ(kill_reason([](LogonAck&) {}), std::nullopt);
  EXPECT_EQ(kill_reason([](LogonAck& ack) { ++ack.throttle_limit; }),
            KillReason::kImpossibleMessage);
  EXPECT_EQ(kill_reason([](LogonAck& ack) { ++ack.throttle_window_ns; }),
            KillReason::kImpossibleMessage);
  EXPECT_EQ(kill_reason([](LogonAck& ack) { ++ack.max_quote_entries; }),
            KillReason::kImpossibleMessage);
}

TEST(Maker, RefusesAnswersThatCannotBe) {
  const auto kill_reason = [](RejectReason reason) {
    Pit pit;
    pit.Start();
    pit.Advance(200 * kMillisecond);
    const int requests = 1 + pit.CountSent(MessageType::kMassQuote);
    pit.HoldRequests();
    pit.MoveFuture(100);
    pit.Receive(Reject{.request_seq = static_cast<std::uint32_t>(requests + 1),
                       .reason = reason});
    return pit.maker().kill_reason();
  };
  EXPECT_EQ(kill_reason(RejectReason::kThrottled), std::nullopt);
  EXPECT_EQ(kill_reason(RejectReason::kBadPrice),
            KillReason::kImpossibleMessage);
  // Protection has not acted.
  EXPECT_EQ(kill_reason(RejectReason::kQuotesBlocked),
            KillReason::kImpossibleMessage);

  Pit pit;
  pit.HoldFrom(MessageType::kLogon);
  pit.Connect();
  // Nothing can be deleted before the logon.
  pit.Receive(QuotesDeleted{.product = Product::kOptions});
  EXPECT_EQ(pit.maker().kill_reason(), KillReason::kImpossibleMessage);
}

TEST(Maker, RepeatsItsSettingsAfterARejection) {
  SimConfig config = SmallPit();
  config.maker.protection_window = kSecond;
  config.maker.protection_volume = 15;
  Pit pit(config);
  pit.RejectNext(MessageType::kSetProtection, 1);
  pit.Start();
  pit.Advance(200 * kMillisecond);
  EXPECT_EQ(pit.CountSent(MessageType::kSetProtection), 2);
  ASSERT_EQ(pit.maker().state(), MakerState::kQuoting);

  pit.RejectNext(MessageType::kReactivateQuotes, 1);
  pit.Trade(1, Side::kBid, 10);
  pit.Trade(2, Side::kBid, 10);
  ASSERT_EQ(pit.maker().state(), MakerState::kBlocked);
  pit.Advance(500 * kMillisecond);
  EXPECT_EQ(pit.CountSent(MessageType::kReactivateQuotes), 2);
  EXPECT_EQ(pit.maker().state(), MakerState::kQuoting);
}

// Each side ends a connection from which it hears nothing for three seconds.
TEST(Maker, KeepsAQuietConnection) {
  Pit pit;
  pit.Start();
  pit.Advance(10 * kSecond);
  EXPECT_TRUE(pit.is_connected());
  EXPECT_EQ(pit.resting_quotes(), kAllQuotes);
}

TEST(Maker, ClosesASilentConnection) {
  Pit pit;
  pit.Start();
  // The exchange has sent something in the last second.
  pit.Advance(500 * kMillisecond);
  pit.loses_responses = true;
  pit.Advance(1'900 * kMillisecond);
  EXPECT_TRUE(pit.is_connected());
  pit.Advance(1'100 * kMillisecond);
  EXPECT_FALSE(pit.is_connected());
  EXPECT_TRUE(pit.maker().wants_connection());
}

TEST(Maker, RestartRebuildsPosition) {
  Pit pit;
  pit.Start();
  pit.Trade(1, Side::kAsk, 4);
  pit.Trade(2, Side::kBid, 7);
  pit.Trade(6, Side::kAsk, 3);
  EXPECT_EQ(pit.position(1), 4);
  EXPECT_EQ(pit.position(2), -7);
  for (int restart = 0; restart < 2; ++restart) {
    pit.RestartMaker();
    EXPECT_FALSE(pit.maker().orders().position_is_certain());
    pit.Start();
    pit.Advance(300 * kMillisecond);
    EXPECT_TRUE(pit.maker().orders().position_is_certain());
    for (InstrumentId i = 0; i <= 6; ++i)
      EXPECT_EQ(pit.maker().orders().position(i), pit.position(i)) << i;
    EXPECT_EQ(pit.resting_quotes(), kAllQuotes);
  }
}

// Risk

void ExpectNoMoreActivity(Pit& pit) {
  EXPECT_EQ(pit.maker().state(), MakerState::kKilled);
  EXPECT_FALSE(pit.maker().wants_connection());
  EXPECT_EQ(pit.resting_quotes(), 0);
  pit.TakeSent();
  pit.MoveFuture(500);
  pit.Advance(500 * kMillisecond);
  EXPECT_THAT(pit.TakeSent(), IsEmpty());
}

TEST(Risk, CollarBlocksAndKills) {
  SimConfig config = SmallPit();
  // The configuration check would refuse this. It stands for an error in the
  // calculation of the quotes.
  config.maker.price_collar = 50;
  Pit pit(config);
  pit.Start();
  EXPECT_EQ(pit.maker().kill_reason(), KillReason::kPriceTooFar);
  EXPECT_THAT(pit.TakeSent(),
              ElementsAre(Pit::Sent{0, MessageType::kLogon},
                          Pit::Sent{0, MessageType::kDeleteAllQuotes}));
  EXPECT_EQ(CountRecords(pit, RecordType::kPriceBlocked), 1);
  EXPECT_EQ(CountRecords(pit, RecordType::kKillSwitch), 1);
  ExpectNoMoreActivity(pit);
}

TEST(Risk, KillSwitchDeletesEverything) {
  struct Case {
    KillReason reason;
    std::function<void(Pit&)> cause;
  };
  const std::vector<Case> cases = {
      {KillReason::kOperator, [](Pit& pit) { pit.Kill(); }},
      {KillReason::kSequence,
       [](Pit& pit) {
         pit.Receive(Reject{.reason = RejectReason::kSequence});
       }},
      {KillReason::kImpossibleMessage,
       [](Pit& pit) { pit.Receive(Ack{.request_seq = 99}); }},
      {KillReason::kImpossibleMessage,
       [](Pit& pit) {
         pit.Receive(
             Reject{.request_seq = 99, .reason = RejectReason::kThrottled});
       }},
      {KillReason::kImpossibleMessage,
       [](Pit& pit) {
         pit.Receive(Fill{.order_id = 999, .qty = 1, .instrument = 1});
       }},
  };
  for (const Case& test : cases) {
    Pit pit;
    pit.Start();
    ASSERT_EQ(pit.resting_quotes(), kAllQuotes);
    pit.TakeSent();
    test.cause(pit);
    EXPECT_EQ(pit.maker().kill_reason(), test.reason);
    EXPECT_EQ(pit.CountSent(MessageType::kDeleteAllQuotes), 1);
    ExpectNoMoreActivity(pit);
  }
}

TEST(Risk, KillSwitchWithoutBudget) {
  Pit pit;
  pit.Start();
  // Five of five messages, the last of which is for deleting.
  pit.MoveFuture(1'000);
  pit.Advance(200 * kMillisecond);
  pit.MoveFuture(100);
  ASSERT_EQ(pit.resting_quotes(), kAllQuotes);
  while (pit.maker().budget().Available(pit.now()) > 1) pit.MoveFuture(100);
  pit.TakeSent();
  const TimeNs start = pit.now();
  pit.RejectNext(MessageType::kDeleteAllQuotes, 3);
  pit.Kill();
  pit.Advance(10 * kMillisecond);
  EXPECT_THAT(
      pit.TakeSent(),
      ElementsAre(
          Pit::Sent{start, MessageType::kDeleteAllQuotes},
          Pit::Sent{start + kMillisecond, MessageType::kDeleteAllQuotes},
          Pit::Sent{start + 2 * kMillisecond, MessageType::kDeleteAllQuotes},
          Pit::Sent{start + 3 * kMillisecond, MessageType::kDeleteAllQuotes}));
  EXPECT_TRUE(pit.is_connected());
  ExpectNoMoreActivity(pit);
}

TEST(Risk, KillSwitchClosesASilentConnection) {
  Pit pit;
  pit.Start();
  pit.HoldRequests();
  pit.Kill();
  pit.Advance(99 * kMillisecond);
  EXPECT_FALSE(pit.wants_to_close());
  EXPECT_EQ(pit.resting_quotes(), kAllQuotes);
  pit.Advance(kMillisecond);
  EXPECT_TRUE(pit.wants_to_close());
  // The deletion is lost, but the exchange notices the end of the connection.
  pit.Disconnect();
  EXPECT_FALSE(pit.maker().wants_connection());
  EXPECT_EQ(pit.resting_quotes(), 0);
}

// Four deletions are on their way, and there may be no fifth.
TEST(Risk, KillSwitchClosesIfItCannotDelete) {
  SimConfig config = SmallPit();
  config.maker.policy = "delete_requote";
  config.world.throttle_limit = 100;
  Pit pit(config);
  pit.Start();
  pit.HoldRequests();
  for (int i = 0; i < 4; ++i) pit.MoveFuture(1'000);
  ASSERT_EQ(pit.CountSent(MessageType::kDeleteAllQuotes), 4);
  EXPECT_FALSE(pit.wants_to_close());
  pit.Kill();
  EXPECT_EQ(pit.CountSent(MessageType::kDeleteAllQuotes), 4);
  EXPECT_TRUE(pit.wants_to_close());
}

// After an impossible message nobody knows where the next one begins. So the
// market maker would not see that its deletion was rejected either.
TEST(Risk, KillSwitchClosesIfItCannotRead) {
  Pit pit;
  pit.Start();
  pit.HoldRequests();
  pit.Receive(Ack{.request_seq = 99});
  ASSERT_EQ(pit.maker().kill_reason(), KillReason::kImpossibleMessage);
  EXPECT_EQ(pit.CountSent(MessageType::kDeleteAllQuotes), 1);
  EXPECT_TRUE(pit.wants_to_close());
}

// Hedging

TEST(Hedger, BringsDeltaToZero) {
  SimConfig config = SmallPit();
  config.maker.quote_size = 100;
  config.maker.max_position = 1'000;
  config.maker.hedge_band = 2;
  Pit pit(config);
  pit.Start();
  Qty qty = 20;
  for (const Side side : {Side::kAsk, Side::kAsk, Side::kBid}) {
    pit.Trade(3, side, qty);
    qty += 33;
    // The hedge needs two messages.
    pit.Advance(200 * kMillisecond);
    EXPECT_LE(std::abs(pit.maker().exposure().delta), 0.5);
    EXPECT_NE(pit.position(kFutureId), 0);
  }
  EXPECT_EQ(pit.maker().orders().position(kFutureId), pit.position(kFutureId));
}

// The bid is gone, and a second packet with the new one is to follow. The fill
// comes between the two.
TEST(Hedger, UsesNoHalfTransaction) {
  SimConfig config = SmallPit();
  config.maker.quote_size = 100;
  config.maker.max_position = 1'000;
  Pit pit(config);
  pit.Start();
  pit.Advance(200 * kMillisecond);
  const FeedHandler& feed = pit.maker().feed();
  const Order& bid =
      feed.book().order(feed.book().Front(kFutureId, Side::kBid));
  struct {
    PacketHeader header;
    OrderDelete message;
  } const packet{.header = {.seq = feed.next_seq(),
                            .epoch = 1,
                            .length = sizeof(packet),
                            .msg_count = 1},
                 .message = {.order_id = bid.id}};
  pit.ReceivePacket(AsBytes(packet));
  ASSERT_EQ(feed.book().Front(kFutureId, Side::kBid), OrderBook::kNoSlot);
  ASSERT_EQ(feed.state(), FeedState::kInSync);
  pit.Trade(3, Side::kAsk, 100);
  EXPECT_EQ(pit.CountSent(MessageType::kNewOrder), 1);
  EXPECT_LE(std::abs(pit.maker().exposure().delta), 0.5);
}

// The IDs of the market maker's quotes, from the exchange's journal.
std::set<OrderId> QuoteIds(const Pit& pit) {
  std::set<OrderId> ids;
  for (const Record& record : pit.records()) {
    if (record.type != RecordType::kQuoteChange) continue;
    const auto change = BodyOf<QuoteChange>(record);
    if (change.order_id != 0) ids.insert(change.order_id);
  }
  return ids;
}

std::set<OrderId> IdsIn(const std::vector<OwnOrders>& ranges) {
  std::set<OrderId> ids;
  for (const OwnOrders& range : ranges)
    for (OrderId id = range.first; id <= range.last; ++id) ids.insert(id);
  return ids;
}

TEST(Maker, TellsFitPathWhichOrdersAreItsOwn) {
  Pit pit;
  pit.Start();
  pit.Advance(200 * kMillisecond);
  // The orders of earlier sessions are gone.
  EXPECT_TRUE(pit.own_orders.at(0).empty());
  const std::set<OrderId> told = IdsIn(pit.own_orders);
  EXPECT_EQ(told.size(), 12u);
  EXPECT_EQ(told, QuoteIds(pit));

  // What finds no room is told in one piece as soon as there is some.
  pit.own_orders.clear();
  pit.takes_own_orders = false;
  for (int i = 0; i < 3; ++i) {
    pit.MoveFuture(500);
    pit.Advance(200 * kMillisecond);
  }
  std::set<OrderId> later = QuoteIds(pit);
  for (const OrderId id : told) later.erase(id);
  ASSERT_GT(later.size(), 12u);
  pit.takes_own_orders = true;
  pit.Advance(200 * kMillisecond);
  ASSERT_EQ(pit.own_orders.size(), 1u);
  EXPECT_EQ(pit.own_orders[0].first, *later.begin());
  EXPECT_EQ(pit.own_orders[0].last, *later.rbegin());
}

TEST(Maker, TellsFitPathOfEachAnswerSeparately) {
  Pit pit;
  pit.Start();
  pit.Advance(200 * kMillisecond);
  pit.joins_answers = true;
  pit.HoldRequests();
  pit.MoveFuture(500);
  pit.Advance(kMillisecond);
  ASSERT_GE(pit.CountSent(MessageType::kMassQuote), 3);
  pit.ReleaseRequests();
  pit.Advance(200 * kMillisecond);
  EXPECT_EQ(IdsIn(pit.own_orders), QuoteIds(pit));
}

TEST(Maker, TellsFitPathOfLostAnswers) {
  Pit pit;
  pit.Start();
  pit.Advance(200 * kMillisecond);
  pit.Disconnect();
  EXPECT_EQ(pit.lost_own_orders, 0);  // It knows all its orders.
  pit.Connect();
  pit.Advance(200 * kMillisecond);
  ASSERT_EQ(pit.maker().state(), MakerState::kQuoting);

  // The fit path has not heard of some orders yet either.
  pit.takes_own_orders = false;
  pit.MoveFuture(500);
  pit.Advance(200 * kMillisecond);
  pit.own_orders.clear();
  pit.HoldRequests();
  pit.MoveFuture(500);
  pit.Disconnect();
  EXPECT_EQ(pit.lost_own_orders, 1);
  pit.takes_own_orders = true;
  pit.Advance(10 * kMillisecond);
  // Else the fit path would think that it knows everything.
  EXPECT_THAT(pit.own_orders, IsEmpty());
  pit.ReleaseRequests();
  pit.Connect();
  pit.Advance(200 * kMillisecond);
  EXPECT_THAT(pit.own_orders, Not(IsEmpty()));
}

TEST(Hedger, WaitsWhileBlind) {
  SimConfig config = SmallPit();
  config.maker.quote_size = 100;
  config.maker.max_position = 1'000;
  config.maker.gap_action = "keep";
  Pit pit(config);
  pit.Start();
  pit.Advance(200 * kMillisecond);
  pit.LoseFeed(true);
  AdvanceUntilBlind(pit);
  pit.Trade(3, Side::kAsk, 100);
  ASSERT_GT(std::abs(pit.maker().exposure().delta), 25);
  pit.Advance(500 * kMillisecond);
  EXPECT_EQ(pit.CountSent(MessageType::kNewOrder), 0);
  pit.LoseFeed(false);
  pit.Advance(10 * kMillisecond);
  EXPECT_EQ(pit.CountSent(MessageType::kNewOrder), 1);
  EXPECT_LE(std::abs(pit.maker().exposure().delta), 0.5);
}

}  // namespace
}  // namespace strikeline
