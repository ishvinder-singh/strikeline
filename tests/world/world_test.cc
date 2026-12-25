#include "world/world.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <map>
#include <set>
#include <vector>

#include "base/time.h"
#include "base/types.h"
#include "book/order_book.h"
#include "exchange/exchange_config.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "journal/records.h"
#include "pricing/contracts.h"
#include "pricing/svi.h"
#include "pricing/vol_surface.h"
#include "protocol/order_messages.h"
#include "tests/world/world_runner.h"
#include "world/script.h"
#include "world/world_config.h"

namespace strikeline {
namespace {

constexpr ParticipantId kFirstSniper = kFirstQuoter + 2;

QuoteEntry QuoteBoth(InstrumentId option, std::int32_t bid, std::int32_t ask,
                     Qty qty) {
  return {.instrument = option,
          .sides = QuoteEntry::kBidBit | QuoteEntry::kAskBit,
          .bid_price = Price(bid),
          .bid_qty = qty,
          .ask_price = Price(ask),
          .ask_qty = qty};
}

std::int32_t RoundToTick(double price) {
  return static_cast<std::int32_t>(std::lround(price / 10)) * 10;
}

WorldScript MoveTo(std::int32_t value, TimeNs time) {
  WorldScript script;
  script.moves = {{.time = time, .value = Price(value)}};
  return script;
}

// Nothing but moves of the future, and snipers.
WorldConfig Quiet() {
  WorldConfig config;
  config.surface_sd = 0;
  config.quoters = 0;
  config.taker_rate = 0;
  return config;
}

// The values that the hidden surface gives must be possible: as functions of
// the strike, calls fall, are convex, and are worth more the later they expire.
// These prices know nothing of the check that VolSurface uses.
TEST(World, HiddenSurfaceIsArbitrageFree) {
  constexpr int kPoints = 200;
  for (const bool bumped : {false, true}) {
    const WorldConfig config;
    VolSurface surface = MakeSurface(config);
    surface.bumped = bumped;
    const Contracts contracts = MakeContracts(config);
    for (int step = 0; step <= 30; ++step) {
      surface.factor = kLowestSurfaceFactor + 0.01 * step;
      std::vector<double> earlier(kPoints + 1, 0);
      for (std::size_t expiry = 0; expiry < 3; ++expiry) {
        std::vector<double> calls;
        for (int i = 0; i <= kPoints; ++i) {
          const Price strike(350'000 + 1'500 * i);
          calls.push_back(PriceOption(contracts,
                                      {.strike = strike,
                                       .expiry = expiry,
                                       .type = OptionType::kCall},
                                      surface, 500'025)
                              .value);
        }
        for (std::size_t i = 1; i < kPoints; ++i) {
          ASSERT_LT(calls[i + 1], calls[i]);
          // 1e-6 price units allow for rounding.
          ASSERT_GT(calls[i - 1] - 2 * calls[i] + calls[i + 1], -1e-6)
              << "expiry " << expiry << " factor " << surface.factor
              << " point " << i << (bumped ? " bumped" : "");
          ASSERT_GT(calls[i], earlier[i] - 1e-6);
        }
        earlier = calls;
        ASSERT_TRUE(bumped || HasNoButterflyArbitrage(
                                  Scale(surface.curves[expiry], surface.factor),
                                  std::log(0.7), std::log(1.3)));
      }
    }
  }
}

TEST(World, MovesHaveTheConfiguredRateAndSize) {
  WorldConfig config = Quiet();
  config.move_rate = 1'000;
  config.move_size = 200;
  WorldRunner runner(config);
  runner.RunUntil(50 * kSecond);
  const auto moves = runner.All<FutureMove>();
  // 9.7% of the moves round to zero, because they are smaller than half a tick.
  const auto count = static_cast<double>(moves.size() - 1);
  EXPECT_NEAR(count, 50'000 * (1 - 0.0972), 700);
  double squares = 0;
  std::int32_t last = 500'025;
  for (const auto& [time, move] : moves) {
    EXPECT_EQ(move.old_value.units(), last);
    last = move.new_value.units();
    const double size = last - move.old_value.units();
    squares += size * size;
  }
  // 3% of the moves have 16 times the variance, and rounding adds a twelfth of
  // the squared tick.
  const double expected = 40'000 * (0.97 + 0.03 * 16) + 2'500 / 12.0;
  EXPECT_NEAR(squares / 50'000, expected, 0.05 * expected);
}

TEST(World, SurfaceRevertsToItsMean) {
  WorldConfig config = Quiet();
  config.move_rate = 0;
  config.surface_sd = 0.05;
  config.surface_half_life = kSecond;
  WorldRunner runner(config);
  runner.RunUntil(4'000 * kSecond);
  const auto changes = runner.All<SurfaceChange>();
  ASSERT_EQ(changes.size(), 40'000u);
  double sum = 0;
  double squares = 0;
  double products = 0;
  double last = 0;
  for (const auto& [time, change] : changes) {
    EXPECT_GE(change.factor, kLowestSurfaceFactor);
    EXPECT_LE(change.factor, kHighestSurfaceFactor);
    const double level = std::log(change.factor);
    sum += level;
    squares += level * level;
    products += level * last;
    last = level;
  }
  EXPECT_NEAR(sum / 40'000, 0, 0.004);
  EXPECT_NEAR(std::sqrt(squares / 40'000), 0.05, 0.003);
  // Half of a deviation is left after 1 s, so 0.5^0.1 after 100 ms.
  EXPECT_NEAR(products / squares, std::pow(0.5, 0.1), 0.01);
}

TEST(World, QuotersFollowTheFuture) {
  WorldConfig config = Quiet();
  config.quoters = 2;
  config.quoter_noise = 0;
  config.move_rate = 100;
  WorldRunner runner(config);
  const OrderBook& book = runner.world().exchange().book(Product::kOptions);
  std::set<Price> futures;
  for (TimeNs time = 0; time < 5 * kSecond; time += 10 * kMillisecond) {
    runner.RunUntil(time);
    futures.insert(runner.world().future());
    for (const InstrumentId option :
         std::to_array<InstrumentId>({33, 34, 99, 100, 165, 166})) {
      const double value = runner.world().TrueValue(option);
      for (const Side side : kSides) {
        const Price best = book.order(book.Front(option, side)).price;
        const double expected = value + (side == Side::kBid ? -120 : 120);
        // The future is less than 100 from where the quoter saw it last, which
        // is 50 as it moves in ticks of 50. Prices are rounded to 10.
        ASSERT_NEAR(best.units(), expected, 50 + 10) << option;
      }
    }
  }
  EXPECT_GT(futures.size(), 20u);
}

TEST(World, QuoterNoiseHasTheConfiguredSize) {
  WorldConfig config = Quiet();
  config.move_rate = 0;
  config.quoters = 1;
  WorldRunner runner(config);
  const VolSurface& surface = runner.world().surface();
  const Contracts& contracts = runner.world().contracts();
  double squares = 0;
  int count = 0;
  for (TimeNs time = 50 * kMillisecond; time < 20 * kSecond;
       time += 100 * kMillisecond) {
    runner.RunUntil(time);
    const OrderBook& book = runner.world().exchange().book(Product::kOptions);
    for (const InstrumentId option :
         std::to_array<InstrumentId>({33, 99, 165})) {
      const OptionPrice price =
          PriceOption(contracts, contracts.option(option), surface, 500'025);
      const double middle =
          0.5 * (book.order(book.Front(option, Side::kBid)).price.units() +
                 book.order(book.Front(option, Side::kAsk)).price.units());
      const double volatility = std::vector<double>{
          0.18, 0.19, 0.20}[contracts.option(option).expiry];
      const double noise = (middle - price.value) / (price.vega * volatility);
      squares += noise * noise;
      ++count;
    }
  }
  EXPECT_NEAR(std::sqrt(squares / count), 0.0025, 0.0003);
}

TEST(World, CrossingBackgroundQuoteStaysEmpty) {
  constexpr InstrumentId kOption = 33;  // a call
  WorldConfig config = Quiet();
  config.quoters = 1;
  config.snipers = 0;
  WorldRunner runner(config, MoveTo(498'025, 2 * kMillisecond));
  const auto quote = [&](Side side) {
    return runner.world().exchange().FindQuote(kFirstQuoter, kOption, side);
  };
  const std::int32_t value = RoundToTick(runner.world().TrueValue(kOption));
  runner.LogOnMaker();
  runner.SendQuotes({QuoteBoth(kOption, value - 60, value + 60, 5)});
  EXPECT_NE(quote(Side::kAsk), nullptr);
  // After the fall, the quoter would sell for less than the maker still bids.
  runner.RunUntil(2 * kMillisecond);
  EXPECT_EQ(quote(Side::kAsk), nullptr);
  ASSERT_NE(quote(Side::kBid), nullptr);
  EXPECT_LT(quote(Side::kBid)->price.units(), value - 500);

  // It does not come back when the maker has gone, only with the next refresh.
  runner.SendQuotes({{.instrument = kOption, .sides = 3}});
  runner.RunUntil(10 * kMillisecond - 1);
  EXPECT_EQ(quote(Side::kAsk), nullptr);
  runner.RunUntil(10 * kMillisecond);
  EXPECT_NE(quote(Side::kAsk), nullptr);
}

TEST(World, TakersTradeAtTheBestPriceUnlessItIsTooFar) {
  WorldConfig config = Quiet();
  config.move_rate = 0;
  config.quoters = 1;
  config.quoter_qty = 1'000;
  config.quoter_noise = 0;
  config.taker_rate = 2'000;
  WorldRunner runner(config);
  runner.RunUntil(10 * kSecond);
  const auto orders = runner.All<TraderOrder>();
  EXPECT_NEAR(static_cast<double>(orders.size()), 20'000, 800);
  std::map<Qty, int> sizes;
  std::map<std::size_t, int> expiries;
  int buys = 0;
  int near = 0;
  for (const auto& [time, order] : orders) {
    EXPECT_EQ(order.participant, kTakers);
    EXPECT_EQ(order.trader, TraderKind::kOrdinary);
    ++sizes[order.qty];
    buys += order.side == Side::kBid ? 1 : 0;
    const OptionContract& option =
        runner.world().contracts().option(order.instrument);
    ++expiries[option.expiry];
    const double step =
        runner.world().contracts().expiries()[option.expiry].strike_step;
    const double steps = (option.strike.units() - 500'025) / step;
    near += std::abs(steps) < 4.5 ? 1 : 0;
  }
  EXPECT_THAT(sizes, testing::SizeIs(5));
  for (const auto& [qty, count] : sizes) EXPECT_NEAR(count, 4'000, 300) << qty;
  for (const auto& [i, count] : expiries) EXPECT_NEAR(count, 6'667, 400) << i;
  EXPECT_NEAR(buys, 10'000, 400);
  // Of the weights exp(-(n / 8)^2) of 33 strikes, the 9 in the middle
  // have 57.6%.
  EXPECT_NEAR(near, 0.576 * 20'000, 400);
  // Every order found the quoter's price.
  EXPECT_EQ(runner.All<MatchMade>().size(), orders.size());

  config.taker_max_cost = 100;  // the quoter asks for 120
  WorldRunner expensive(config);
  expensive.RunUntil(kSecond);
  EXPECT_THAT(expensive.All<TraderOrder>(), testing::IsEmpty());
}

// The future falls at 10 ms, and the maker's quotes are too high from then on.
class SniperTest : public testing::Test {
 protected:
  static constexpr TimeNs kMove = 10 * kMillisecond;

  // The maker's quotes in options 33 to 36, around their values. Option 33 is
  // a call and 34 a put, and so on.
  static void EnterQuotes(WorldRunner& runner) {
    runner.LogOnMaker();
    std::vector<QuoteEntry> entries;
    for (InstrumentId option = 33; option <= 36; ++option) {
      const std::int32_t value = RoundToTick(runner.world().TrueValue(option));
      entries.push_back(
          QuoteBoth(option, value - 60, value + 60, option == 35 ? 20 : 10));
    }
    runner.SendQuotes(entries);
  }
};

TEST_F(SniperTest, TakesStaleQuotesLargestEdgeFirst) {
  const WorldConfig config = Quiet();
  WorldRunner runner(config, MoveTo(498'025, kMove));
  EnterQuotes(runner);
  runner.RunUntil(kMove);
  std::map<InstrumentId, double> edges;
  for (InstrumentId option = 33; option <= 36; ++option) {
    const Side side = option % 2 == 1 ? Side::kBid : Side::kAsk;
    const Order& quote =
        *runner.world().exchange().FindQuote(kMaker, option, side);
    edges[option] =
        std::abs(quote.price.units() - runner.world().TrueValue(option)) *
        quote.qty;
  }
  EXPECT_THAT(runner.All<TraderOrder>(), testing::IsEmpty());
  runner.RunUntil(kMove + config.sniper_latency - 1);
  EXPECT_THAT(runner.All<TraderOrder>(), testing::IsEmpty());
  runner.RunUntil(kMove + config.sniper_latency);

  const auto orders = runner.All<TraderOrder>();
  // It sells the calls that are too dear, and buys the puts that are too cheap.
  ASSERT_THAT(orders, testing::SizeIs(4));
  double last = 1e12;
  for (const auto& [time, order] : orders) {
    EXPECT_EQ(time, kMove + config.sniper_latency);
    EXPECT_EQ(order.participant, kFirstQuoter);  // there are no quoters
    EXPECT_EQ(order.trader, TraderKind::kSniper);
    EXPECT_EQ(order.side, order.instrument % 2 == 1 ? Side::kAsk : Side::kBid);
    EXPECT_EQ(order.qty, order.instrument == 35 ? 20 : 10);
    EXPECT_LT(edges[order.instrument], last);
    last = edges[order.instrument];
  }
  EXPECT_EQ(orders[0].body.instrument, 35);  // twice the size
  EXPECT_THAT(runner.All<MatchMade>(), testing::SizeIs(4));
}

TEST_F(SniperTest, LeavesGoodQuotesAlone) {
  WorldRunner runner(Quiet(), MoveTo(500'075, kMove));
  EnterQuotes(runner);
  runner.RunUntil(kSecond);
  // The move of 50 changes the values by about 25, less than the half spread.
  EXPECT_THAT(runner.All<FutureMove>(), testing::SizeIs(2));
  EXPECT_THAT(runner.All<TraderOrder>(), testing::IsEmpty());
}

// And the deferral, and that it only takes quotes that are still there.
TEST(World, SniperRespectsItsLimit) {
  WorldConfig config = Quiet();
  config.sniper_limit = 2;
  config.deferral = kMillisecond;
  WorldRunner runner(config, MoveTo(498'025, 10 * kMillisecond));
  runner.LogOnMaker();
  std::vector<QuoteEntry> entries;
  for (InstrumentId option = 33; option <= 36; ++option) {
    const std::int32_t value = RoundToTick(runner.world().TrueValue(option));
    entries.push_back(QuoteBoth(option, value - 60, value + 60, 10));
  }
  runner.SendQuotes(entries);
  // This quote is gone before the move.
  runner.SendQuotes({{.instrument = 34, .sides = 3}});
  runner.RunUntil(11 * kMillisecond);

  // Three orders for the quotes that were left; the exchange refuses the third.
  EXPECT_THAT(runner.All<TraderOrder>(), testing::SizeIs(3));
  std::vector<int> reasons;
  for (const auto& [time, request] : runner.All<RequestHandled>()) {
    if (request.participant == kFirstQuoter)
      reasons.push_back(request.reject_reason);
  }
  EXPECT_THAT(reasons, testing::ElementsAre(0, 0, 3));
  // The others wait like every order that could trade.
  EXPECT_THAT(runner.All<MatchMade>(), testing::IsEmpty());
  runner.RunUntil(12 * kMillisecond);
  const auto matches = runner.All<MatchMade>();
  ASSERT_THAT(matches, testing::SizeIs(2));
  EXPECT_EQ(matches[0].time, 11 * kMillisecond + config.sniper_latency);
}

TEST(World, FollowsAScript) {
  WorldConfig config = Quiet();
  config.quoters = 2;
  config.quoter_noise = 0;
  WorldScript script;
  ASSERT_EQ(ReadMoves("5ms, 499025\n5ms, 498025\n", script), "");
  ASSERT_EQ(ReadTrades("5ms, ordinary, 33, sell, 7\n5ms, sniper, 34, buy, 30\n"
                       "6ms, ordinary, 0, buy, 100\n",
                       config, script),
            "");
  WorldRunner runner(config, script);
  runner.RunUntil(kSecond);
  const auto moves = runner.All<FutureMove>();
  ASSERT_THAT(moves, testing::SizeIs(3));  // with the first orders
  EXPECT_EQ(moves[2].time, 5 * kMillisecond);
  EXPECT_EQ(moves[2].body.new_value, Price(498'025));
  EXPECT_EQ(moves[2].body.packet, 3u);
  const auto orders = runner.All<TraderOrder>();
  ASSERT_THAT(orders, testing::SizeIs(3));
  EXPECT_EQ(orders[0].body.participant, kTakers);
  EXPECT_EQ(orders[1].body.participant, kFirstSniper);
  EXPECT_EQ(orders[2].body.price, Price(498'050));
  // The second one trades with both quoters.
  EXPECT_THAT(runner.All<MatchMade>(), testing::SizeIs(4));
}

TEST(World, RestartEntersTheFirstOrdersAgain) {
  WorldConfig config = Quiet();
  config.quoters = 2;
  WorldRunner runner(config);
  runner.RunUntil(20 * kMillisecond);
  runner.Restart();
  EXPECT_EQ(runner.world().exchange().book(Product::kFuture).order_count(), 2u);
  EXPECT_GT(runner.world().exchange().book(Product::kOptions).order_count(),
            2u * 198u);
  const FutureMove move = runner.All<FutureMove>().back().body;
  EXPECT_EQ(move.old_value, move.new_value);
  EXPECT_EQ(move.packet, 1u);
}

// The random path may not depend on when the exchange has time.
TEST(World, PathDoesNotDependOnDelays) {
  WorldConfig config;
  config.move_rate = 200;
  config.taker_rate = 500;
  WorldRunner prompt(config);
  prompt.RunUntil(2 * kSecond);

  WorldRunner late(config);
  TimeNs now = 0;
  std::uint64_t step = 0;
  while (late.world().NextTimer() <= 2 * kSecond) {
    now = std::max(now, late.world().NextTimer());
    if (++step % 3 == 0) now += static_cast<TimeNs>(step % 7) * kMillisecond;
    late.world().OnTimer(now, late);
  }
  const auto values = [](const WorldRunner& runner) {
    std::vector<std::int32_t> prices;
    for (const auto& [time, move] : runner.All<FutureMove>())
      prices.push_back(move.new_value.units());
    return prices;
  };
  const auto factors = [](const WorldRunner& runner) {
    std::vector<double> all;
    for (const auto& [time, change] : runner.All<SurfaceChange>())
      all.push_back(change.factor);
    return all;
  };
  const auto wishes = [](const WorldRunner& runner) {
    std::vector<std::vector<int>> all;
    for (const auto& [time, order] : runner.All<TraderOrder>()) {
      all.push_back({order.instrument, static_cast<int>(order.side), order.qty,
                     order.price.units()});
    }
    return all;
  };
  EXPECT_GT(values(prompt).size(), 200u);
  EXPECT_EQ(values(prompt), values(late));
  EXPECT_EQ(factors(prompt), factors(late));
  EXPECT_GT(wishes(prompt).size(), 800u);
  EXPECT_EQ(wishes(prompt), wishes(late));
}

TEST_F(SniperTest, OrdersDoNotSurviveARestart) {
  WorldConfig config = Quiet();
  config.sniper_latency = kMillisecond;
  WorldRunner runner(config, MoveTo(498'025, kMove));
  EnterQuotes(runner);
  runner.RunUntil(kMove);
  EXPECT_TRUE(runner.world().next_is_order());
  runner.Restart();
  runner.RunUntil(kSecond);
  EXPECT_THAT(runner.All<TraderOrder>(), testing::IsEmpty());
}

TEST(World, TakersOrderDoesNotSurviveARestart) {
  WorldConfig config = Quiet();
  config.quoters = 1;
  config.taker_rate = 40;
  WorldRunner runner(config);
  while (!runner.world().next_is_order() && runner.now() < kSecond)
    runner.Step();
  ASSERT_TRUE(runner.world().next_is_order());
  const TimeNs decided = runner.now();
  runner.Restart();
  runner.RunUntil(decided);
  EXPECT_THAT(runner.All<TraderOrder>(), testing::IsEmpty());
}

// The next arrival can lie further ahead than a time can say.
TEST(World, TinyRatesMeanNoArrivals) {
  WorldConfig config = Quiet();
  config.move_rate = config.taker_rate = 1e-12;
  WorldRunner runner(config);
  runner.RunUntil(kSecond);
  EXPECT_THAT(runner.All<FutureMove>(), testing::SizeIs(1));
  EXPECT_THAT(runner.All<TraderOrder>(), testing::IsEmpty());
}

}  // namespace
}  // namespace strikeline
