#include "maker/quoter.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "base/time.h"
#include "base/types.h"
#include "maker/edge_rate.h"
#include "maker/maker_config.h"
#include "maker/message_budget.h"
#include "maker/order_state.h"
#include "maker/risk.h"
#include "pricing/black76.h"
#include "pricing/contracts.h"
#include "protocol/order_messages.h"

namespace strikeline {
namespace {

using testing::HasSubstr;

constexpr std::uint8_t kBoth = QuoteEntry::kBidBit | QuoteEntry::kAskBit;

// The options 1 and 2 have the first expiry, 3 and 4 the second, and so on.
Contracts MakeOptions(std::size_t count) {
  const std::vector<Contracts::Expiry> expiries(
      (count + 1) / 2, {.years = 0.1, .strike_step = 5});
  return {expiries, 1, Price(500'000)};
}

// A quoter with its surroundings. Every option is worth 1000 at first, so that
// the quotes should be 940 and 1060. A message has two entries.
class Desk {
 public:
  explicit Desk(const MakerConfig& config, std::size_t options = 6,
                std::uint32_t limit = 10)
      : quoter(config, 2, MakeOptions(options)),
        limits(config.max_delta, config.max_vega),
        orders(options),
        budget({.limit = limit,
                .window = kSecond,
                .jitter_allowance = 0,
                .backoff = 50 * kMillisecond}),
        prices(options, {.value = 1'000, .delta = 0.5, .vega = 100}) {
    EXPECT_TRUE(orders.OnLogonAck({.session_id = 1}));
  }

  QuotePlan Plan() { return quoter.Plan(Situation()); }
  QuotePlan PlanWide() { return quoter.PlanWide(Situation()); }
  [[nodiscard]] Quoter::Situation Situation() const {
    return {.now = now,
            .prices = prices,
            .exposure = exposure,
            .limits = limits,
            .orders = orders,
            .budget = budget,
            .edge_rate = edge_rate,
            .is_old = is_old};
  }

  void Send(const QuotePlan& plan) {
    if (plan.deletes_all) {
      orders.OnDeleteAllSent(++sent);
      budget.OnSend(now);
    }
    for (std::size_t i = 0; i < plan.entries.size(); i += 2) {
      orders.OnMassQuoteSent(
          ++sent, plan.entries.subspan(
                      i, std::min<std::size_t>(2, plan.entries.size() - i)));
      budget.OnSend(now);
    }
  }
  // Quotes that rest already.
  void Rest(InstrumentId option, std::int32_t bid, std::int32_t ask,
            Qty qty = 10) {
    const std::array entries = {QuoteEntry{.instrument = option,
                                           .sides = kBoth,
                                           .bid_price = Price(bid),
                                           .bid_qty = bid > 0 ? qty : 0,
                                           .ask_price = Price(ask),
                                           .ask_qty = ask > 0 ? qty : 0}};
    orders.OnMassQuoteSent(++sent, entries);
    const std::array statuses = {std::byte{
        PackStatus(bid > 0 ? QuoteStatus::kNew : QuoteStatus::kDeleted,
                   ask > 0 ? QuoteStatus::kNew : QuoteStatus::kDeleted)}};
    EXPECT_TRUE(orders.OnMassQuoteAck(
        {.first_order_id = OrderId{10} * option, .request_seq = sent},
        statuses));
  }
  void RestAll() {
    for (std::size_t i = 1; i <= prices.size(); ++i)
      Rest(static_cast<InstrumentId>(i), 940, 1'060);
  }
  void Spend(int messages) {
    for (int i = 0; i < messages; ++i) budget.OnSend(now);
  }
  void SetValue(InstrumentId option, double value) {
    prices[option - std::size_t{1}].value = value;
  }

  TimeNs now = 0;
  Quoter quoter;
  Exposure exposure;
  RiskLimits limits;
  OrderState orders;
  MessageBudget budget;
  std::vector<OptionPrice> prices;
  double edge_rate = 7'500;
  std::array<bool, kMaxExpiries> is_old = {};
  std::uint32_t sent = 0;
};

MakerConfig ConfigOf(const char* policy) {
  MakerConfig config;
  config.policy = policy;
  config.vol_source = "true";
  return config;
}

// Like "1 940/1060, 2 -/1060 | 3 0/- | later": messages with their entries. "-"
// is a side that stays, 0 one that is deleted.
std::string Describe(const QuotePlan& plan) {
  std::string text = plan.deletes_all ? "delete all" : "";
  const auto side = [](std::uint8_t bit, const QuoteEntry& entry, Price price,
                       Qty qty) -> std::string {
    if ((entry.sides & bit) == 0) return "-";
    return qty == 0 ? "0" : std::to_string(price.units());
  };
  for (std::size_t i = 0; i < plan.entries.size(); ++i) {
    const QuoteEntry& entry = plan.entries[i];
    if (i > 0) text += i % 2 == 0 ? " | " : ", ";
    text += std::to_string(entry.instrument) + " " +
            side(QuoteEntry::kBidBit, entry, entry.bid_price, entry.bid_qty) +
            "/" +
            side(QuoteEntry::kAskBit, entry, entry.ask_price, entry.ask_qty);
  }
  if (plan.needs_messages) text += text.empty() ? "later" : " | later";
  return text;
}

TEST(Quoter, PolicyTable) {
  // 6 options, 2 per message, 10 messages per second. Option 2 falls to 900,
  // so its bid loses 40, and option 5 rises to 1100, so its ask does. Option 4
  // falls to 860 and loses 80. Option 3 only moves by 30.
  const auto moved = [](const char* policy, int spent) {
    Desk desk(ConfigOf(policy));
    desk.RestAll();
    desk.SetValue(2, 900);
    desk.SetValue(3, 1'030);
    desk.SetValue(4, 860);
    desk.SetValue(5, 1'100);
    desk.Spend(spent);
    return Describe(desk.Plan());
  };
  // 1. In the order of the instruments, although 4 loses most.
  EXPECT_EQ(moved("batch", 0),
            "2 840/960, 3 970/1090 | 4 800/920, 5 1040/1160");
  // 2. One message is left.
  EXPECT_EQ(moved("batch", 9), "2 840/960, 3 970/1090 | later");
  // 3. None is left.
  EXPECT_EQ(moved("batch", 10), "later");
  // 4. The largest loss first, then ties by ID, then the improvement.
  EXPECT_EQ(moved("worst_first", 0),
            "4 800/920, 2 840/960 | 5 1040/1160, 3 970/1090");
  // 5. Small improvements only with more than half of all messages: 5 are left
  // for the first message, and 4 for the second.
  EXPECT_EQ(moved("worst_first", 5),
            "4 800/920, 2 840/960 | 5 1040/1160 | later");
  // 6. The last message is used too.
  EXPECT_EQ(moved("worst_first", 9), "4 800/920, 2 840/960 | later");
  // 7. Any loss deletes everything.
  EXPECT_EQ(moved("delete_requote", 0), "delete all");
  // 8. Two messages for the three losses, and one in reserve: exactly enough.
  EXPECT_EQ(moved("reserve_delete", 7),
            "4 800/920, 2 840/960 | 5 1040/1160 | later");
  // 9. One less, and the reserve deletes everything.
  EXPECT_EQ(moved("reserve_delete", 8), "delete all");
  // 10. Nothing at all is left, for example after a rejection.
  EXPECT_EQ(moved("reserve_delete", 10), "later");
  // 11. One message reaches 4 and 2. What remains is a loss of 40 for 10
  // contracts in 5, and waiting costs 7500 for the second until the first
  // sends expire. So the losing quote is cheaper.
  EXPECT_EQ(moved("cost_based", 8), "4 800/920, 2 840/960 | later");
  // 12. Ties in everything: by ID.
  Desk desk(ConfigOf("worst_first"));
  EXPECT_EQ(Describe(desk.Plan()),
            "1 940/1060, 2 940/1060 | 3 940/1060, 4 940/1060 | "
            "5 940/1060, 6 940/1060");
}

// Only these must leave before the others.
TEST(Quoter, SaysWhichEntriesAreUrgent) {
  const auto urgent = [](const char* policy) {
    Desk desk(ConfigOf(policy));
    desk.RestAll();
    // Option 1 has no room for another change until the exchange answers.
    const std::array same = {QuoteEntry{.instrument = 1,
                                        .sides = kBoth,
                                        .bid_price = Price(940),
                                        .bid_qty = 10,
                                        .ask_price = Price(1'060),
                                        .ask_qty = 10}};
    for (std::size_t i = 0; i < OrderState::kMaxQuoteChanges; ++i)
      desk.orders.OnMassQuoteSent(++desk.sent, same);
    desk.SetValue(1, 900);
    desk.SetValue(2, 1'030);
    desk.SetValue(3, 1'100);
    desk.SetValue(4, 1'030);
    const QuotePlan plan = desk.Plan();
    EXPECT_EQ(plan.urgent, 2u);
    return std::pair(Describe(plan), plan.urgent_entries);
  };
  EXPECT_EQ(urgent("worst_first"),
            std::pair(std::string("3 1040/1160, 2 970/1090 | 4 970/1090"),
                      std::size_t{1}));
  EXPECT_EQ(urgent("batch"),
            std::pair(std::string("2 970/1090, 3 1040/1160 | 4 970/1090"),
                      std::size_t{2}));
}

TEST(Quoter, EmptySidesFirstThenTheFurthestFromTheirTarget) {
  Desk desk(ConfigOf("worst_first"));
  for (InstrumentId option = 1; option <= 5; ++option)
    desk.Rest(option, 940, 1'060);
  desk.Rest(6, 940, 0);
  desk.SetValue(2, 1'020);
  desk.SetValue(3, 1'040);
  desk.SetValue(4, 970);
  desk.SetValue(5, 1'020);
  EXPECT_EQ(Describe(desk.Plan()),
            "6 -/1060, 3 980/1100 | 4 910/1030, 2 960/1080 | 5 960/1080");
}

TEST(Quoter, CostBasedDeletesIfTheLossIsLarger) {
  const auto plan = [](double edge_rate, double hit_rate) {
    MakerConfig config = ConfigOf("cost_based");
    config.hit_rate = hit_rate;
    Desk desk(config);
    desk.RestAll();
    for (InstrumentId option = 1; option <= 6; ++option)
      desk.SetValue(option, 900);
    desk.edge_rate = edge_rate;
    desk.Spend(8);
    desk.now = kSecond / 2;
    return Describe(desk.Plan());
  };
  // One message for two of the six losing bids. The other four lose 40 for 10
  // contracts each, 1600 together. Without quotes for 0.5 s, the market maker
  // would lose half of its rate.
  EXPECT_EQ(plan(3'199, 1), "delete all");
  EXPECT_THAT(plan(3'201, 1), HasSubstr("1 840/960, 2 840/960"));
  EXPECT_THAT(plan(1'601, 0.5), HasSubstr("1 840/960, 2 840/960"));
  EXPECT_EQ(plan(1'599, 0.5), "delete all");
}

TEST(Quoter, QuietWhenNothingChanges) {
  for (const char* policy : {"batch", "worst_first", "delete_requote",
                             "reserve_delete", "cost_based"}) {
    Desk desk(ConfigOf(policy));
    desk.Send(desk.Plan());
    EXPECT_EQ(desk.sent, 3u);
    // Neither while the quotes are in flight, nor for one tick.
    EXPECT_EQ(Describe(desk.Plan()), "") << policy;
    for (InstrumentId option = 1; option <= 6; ++option)
      desk.SetValue(option, 1'010);
    const QuotePlan plan = desk.Plan();
    EXPECT_EQ(Describe(plan), "") << policy;
    EXPECT_EQ(plan.next_retry, kNever);
  }
}

TEST(Quoter, BatchGoesRound) {
  Desk desk(ConfigOf("batch"));
  desk.Spend(9);
  const QuotePlan first = desk.Plan();
  EXPECT_EQ(Describe(first), "1 940/1060, 2 940/1060 | later");
  desk.Send(first);
  // The first two need a change again, but it is the turn of the others.
  desk.now = 2 * kSecond;
  desk.SetValue(1, 1'050);
  desk.SetValue(2, 1'050);
  desk.Spend(9);
  EXPECT_EQ(Describe(desk.Plan()), "3 940/1060, 4 940/1060 | later");
  desk.now = 4 * kSecond;
  EXPECT_EQ(Describe(desk.Plan()),
            "5 940/1060, 6 940/1060 | 1 990/1110, 2 990/1110 | "
            "3 940/1060, 4 940/1060");
}

TEST(Quoter, ChangesAQuoteOnlyForAReason) {
  const auto plan = [](std::int32_t bid, std::int32_t ask, Qty qty,
                       double value) {
    Desk desk(ConfigOf("worst_first"), 1);
    desk.Rest(1, bid, ask, qty);
    desk.SetValue(1, value);
    return Describe(desk.Plan());
  };
  EXPECT_EQ(plan(940, 1'060, 10, 1'000), "");
  EXPECT_EQ(plan(930, 1'060, 10, 1'000), "");           // one tick
  EXPECT_EQ(plan(920, 1'060, 10, 1'000), "1 940/-");    // two ticks
  EXPECT_EQ(plan(940, 1'060, 5, 1'000), "");            // half the quantity
  EXPECT_EQ(plan(940, 1'060, 4, 1'000), "1 940/1060");  // less
  EXPECT_EQ(plan(940, 0, 10, 1'000), "1 -/1060");       // an empty side
  EXPECT_EQ(plan(940, 1'060, 10, 69), "1 0/130");       // no price below a tick
}

// Close to the value, one tick can be the difference between gain and loss.
TEST(Quoter, ReplacesALosingQuoteHoweverCloseTheTargetIs) {
  MakerConfig config = ConfigOf("worst_first");
  config.half_spread = 5;
  config.requote_ticks = 100;
  Desk desk(config, 1);
  desk.Rest(1, 990, 1'010);
  desk.SetValue(1, 989);
  const QuotePlan plan = desk.Plan();
  EXPECT_EQ(plan.urgent, 1u);
  EXPECT_EQ(Describe(plan), "1 980/-");
}

TEST(Quoter, ShiftsBothQuotesAgainstTheExposure) {
  const auto plan = [](double net_delta) {
    Desk desk(ConfigOf("worst_first"), 1);
    desk.exposure.delta = net_delta;
    return Describe(desk.Plan());
  };
  // 0.05 * 400 * 0.5 = 10
  EXPECT_EQ(plan(400), "1 930/1050");
  EXPECT_EQ(plan(-400), "1 950/1070");
  // At most half of the half spread
  EXPECT_EQ(plan(100'000), "1 910/1030");
}

TEST(Quoter, RespectsThePositionLimit) {
  MakerConfig config = ConfigOf("worst_first");
  config.max_position = 10;
  Desk desk(config, 1);
  desk.Send(desk.Plan());
  EXPECT_EQ(desk.orders.WorstCase(1, Side::kBid), 10);
  EXPECT_EQ(desk.orders.WorstCase(1, Side::kAsk), -10);
  const std::array statuses = {
      std::byte{PackStatus(QuoteStatus::kNew, QuoteStatus::kNew)}};
  ASSERT_TRUE(desk.orders.OnMassQuoteAck(
      {.first_order_id = 7, .request_seq = desk.sent}, statuses));
  // Old and new quote together could trade 20, so the old one goes first.
  desk.SetValue(1, 1'050);
  const QuotePlan deletion = desk.Plan();
  EXPECT_EQ(Describe(deletion), "1 0/0");
  desk.Send(deletion);
  EXPECT_EQ(Describe(desk.Plan()), "");
  const std::array deleted = {
      std::byte{PackStatus(QuoteStatus::kDeleted, QuoteStatus::kDeleted)}};
  ASSERT_TRUE(desk.orders.OnMassQuoteAck({.request_seq = desk.sent}, deleted));
  EXPECT_EQ(Describe(desk.Plan()), "1 990/1110");
  // With a position of 4, there is room to buy 6 more and to sell 14.
  ASSERT_FALSE(desk.orders.OnFill({.header = {.seq = 1},
                                   .qty = 4,
                                   .instrument = 1,
                                   .side = Side::kBid,
                                   .is_quote = 1}));
  const QuotePlan plan = desk.Plan();
  ASSERT_EQ(plan.entries.size(), 1u);
  EXPECT_EQ(plan.entries[0].bid_qty, 6);
  EXPECT_EQ(plan.entries[0].ask_qty, 10);
}

TEST(Quoter, DoesNotRepeatRejectedSide) {
  Desk desk(ConfigOf("reserve_delete"), 2);
  desk.Rest(1, 940, 1'060);
  desk.Rest(2, 940, 0);
  desk.quoter.OnRejected(
      0, {.instrument = 2, .side = Side::kAsk, .price = Price(1'060)});
  const QuotePlan plan = desk.Plan();
  EXPECT_EQ(Describe(plan), "");
  EXPECT_EQ(plan.next_retry, 10 * kMillisecond);
  // Another price may go at once.
  desk.SetValue(2, 1'010);
  EXPECT_EQ(Describe(desk.Plan()), "2 -/1070");
  // So may the same one after the delay, but only if messages are plentiful.
  desk.SetValue(2, 1'000);
  desk.quoter.OnRejected(
      0, {.instrument = 2, .side = Side::kAsk, .price = Price(1'060)});
  desk.Spend(5);
  desk.now = 10 * kMillisecond;
  EXPECT_EQ(Describe(desk.Plan()), "later");
  desk.now = 2 * kSecond;
  EXPECT_EQ(Describe(desk.Plan()), "2 -/1060");
}

TEST(Quoter, SendsNoMoreThanFitsInFlight) {
  Desk desk(ConfigOf("batch"), 6, 1'000);
  while (desk.orders.Room() > 1)
    desk.orders.OnOtherSent(++desk.sent, MessageType::kSetProtection);
  // The rest waits for a response and not for the limit.
  EXPECT_EQ(Describe(desk.Plan()), "1 940/1060, 2 940/1060");
}

TEST(Quoter, WidensAroundTheLastValues) {
  Desk desk(ConfigOf("reserve_delete"));
  desk.RestAll();
  EXPECT_EQ(Describe(desk.PlanWide()),
            "1 820/1180, 2 820/1180 | 3 820/1180, 4 820/1180 | "
            "5 820/1180, 6 820/1180");
  // It keeps the reserve too, and does not delete.
  for (InstrumentId option = 1; option <= 6; ++option)
    desk.SetValue(option, 900);
  desk.Spend(8);
  EXPECT_EQ(Describe(desk.PlanWide()), "1 720/1080, 2 720/1080 | later");
}

TEST(Quoter, WidensOnOldSurface) {
  Desk desk(ConfigOf("reserve_delete"));
  desk.RestAll();
  desk.is_old[1] = true;
  EXPECT_EQ(Describe(desk.Plan()), "3 820/1180, 4 820/1180");
  EXPECT_EQ(Describe(desk.Plan()), "3 820/1180, 4 820/1180");
  desk.Rest(3, 820, 1'180);
  desk.Rest(4, 820, 1'180);
  EXPECT_EQ(Describe(desk.Plan()), "");
  // If it is blind too, the quotes do not become wider still.
  EXPECT_EQ(Describe(desk.PlanWide()),
            "1 820/1180, 2 820/1180 | 5 820/1180, 6 820/1180");
  // A bid of a cheap option disappears when it would be below the lowest price.
  desk.SetValue(5, 150);
  EXPECT_GT(desk.quoter.Wanted(desk.Situation(), 5, Side::kBid).qty, 0);
  desk.is_old[2] = true;
  EXPECT_EQ(desk.quoter.Wanted(desk.Situation(), 5, Side::kBid).qty, 0);
  desk.is_old = {};
  EXPECT_EQ(Describe(desk.Plan()), "5 90/210, 3 940/1060 | 4 940/1060");
}

TEST(Risk, QuotesOnlyReducingSides) {
  MakerConfig config = ConfigOf("worst_first");
  config.max_delta = 100;
  config.max_vega = 1'000;
  config.skew = 0;
  const auto plan = [&](Desk& desk, double delta, double vega) {
    desk.exposure = {.delta = delta, .vega = vega};
    desk.limits.Update(desk.exposure);
    return Describe(desk.Plan());
  };
  Desk desk(config, 2);
  desk.prices[1].delta = -0.5;  // a put
  EXPECT_EQ(plan(desk, 100, 0), "1 940/1060, 2 940/1060");
  // Too long: sell calls and buy puts.
  EXPECT_EQ(plan(desk, 101, 0), "1 -/1060, 2 940/-");
  // Until the value is below 80% of the limit.
  EXPECT_EQ(plan(desk, 81, 0), "1 -/1060, 2 940/-");
  EXPECT_EQ(plan(desk, 79, 0), "1 940/1060, 2 940/1060");
  EXPECT_EQ(plan(desk, 81, 0), "1 940/1060, 2 940/1060");
  // Too much volatility sold: buy anything.
  EXPECT_EQ(plan(desk, 0, -1'001), "1 940/-, 2 940/-");
  // Both at once leave only what reduces both.
  EXPECT_EQ(plan(desk, 101, -1'001), "2 940/-");
  // Quotes on the other sides are deleted before empty ones are filled.
  Desk resting(config, 2);
  resting.Rest(1, 940, 1'060);
  EXPECT_EQ(plan(resting, 0, 1'001), "1 0/-, 2 -/1060");
}

TEST(Risk, MeasuresTheExposure) {
  OrderState orders(2);
  ASSERT_TRUE(orders.OnLogonAck({.session_id = 1, .resent_fills = 3}));
  std::uint32_t seq = 0;
  const auto fill = [&](InstrumentId instrument, Side side, Qty qty) {
    EXPECT_TRUE(orders.OnFill({.header = {.flags = kResent, .seq = ++seq},
                               .qty = qty,
                               .instrument = instrument,
                               .side = side}));
  };
  fill(kFutureId, Side::kBid, 7);
  fill(1, Side::kBid, 10);
  fill(2, Side::kAsk, 4);
  const std::array prices = {OptionPrice{.delta = 0.5, .vega = 300},
                             OptionPrice{.delta = -0.25, .vega = 200}};
  const Exposure exposure = MeasureExposure(orders, prices);
  EXPECT_DOUBLE_EQ(exposure.delta, 7 + 5 + 1);
  EXPECT_DOUBLE_EQ(exposure.vega, 30 - 8);
}

TEST(Hedger, HedgesOutsideTheBand) {
  const auto hedge = [](double delta) {
    return FindHedge(delta, 25, Price(500'000), Price(500'050));
  };
  EXPECT_FALSE(hedge(25));
  EXPECT_FALSE(hedge(-25));
  const Hedge sell = hedge(25.6).value_or(Hedge{});
  EXPECT_EQ(sell.side, Side::kAsk);
  EXPECT_EQ(sell.qty, 26);
  EXPECT_EQ(sell.price, Price(499'950));
  const Hedge buy = hedge(-31.4).value_or(Hedge{});
  EXPECT_EQ(buy.side, Side::kBid);
  EXPECT_EQ(buy.qty, 31);
  EXPECT_EQ(buy.price, Price(500'100));
  EXPECT_EQ(hedge(1e9).value_or(Hedge{}).qty, 10'000);
  // No price below one tick.
  EXPECT_EQ(FindHedge(30, 25, Price(50), Price(100)).value_or(Hedge{}).price,
            Price(50));
}

TEST(EdgeRate, FadesOnlyWhileQuoting) {
  EdgeRate rate(1'000);
  EXPECT_EQ(rate.At(10 * kSecond), 1'000);
  rate.SetQuoting(10 * kSecond, true);
  EXPECT_NEAR(rate.At(20 * kSecond), 1'000 * std::exp(-1), 1e-9);
  rate.SetQuoting(15 * kSecond, false);
  EXPECT_NEAR(rate.At(20 * kSecond), 1'000 * std::exp(-0.5), 1e-9);
  rate.SetQuoting(20 * kSecond, true);
  // Edge 500 counts as 50 per second.
  rate.OnTrade(25 * kSecond, 500);
  const double after = 1'000 * std::exp(-1) + 50;
  EXPECT_NEAR(rate.At(25 * kSecond), after, 1e-9);
  EXPECT_NEAR(rate.At(30 * kSecond), after * std::exp(-0.5), 1e-9);
}

}  // namespace
}  // namespace strikeline
