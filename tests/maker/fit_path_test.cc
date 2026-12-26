#include "maker/fit_path.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <map>
#include <span>
#include <vector>

#include "base/random.h"
#include "base/time.h"
#include "base/types.h"
#include "exchange/exchange.h"
#include "exchange/exchange_config.h"
#include "exchange/exchange_sink.h"
#include "journal/records.h"
#include "maker/fit_inputs.h"
#include "maker/order_ages.h"
#include "maker/own_order_set.h"
#include "maker/path_messages.h"
#include "pricing/contracts.h"
#include "pricing/svi.h"
#include "pricing/svi_fit.h"
#include "pricing/vol_surface.h"
#include "protocol/feed_messages.h"
#include "protocol/order_messages.h"
#include "sim/sim_config.h"
#include "tests/seeds.h"
#include "world/world_config.h"

namespace strikeline {
namespace {

using testing::Each;
using testing::ElementsAre;
using testing::IsEmpty;

constexpr double kFuture = 500'025;
constexpr TimeNs kFirstRound = 35 * kMillisecond;
constexpr TimeNs kRound = 100 * kMillisecond;
constexpr TimeNs kSettleTime = 5 * kMillisecond;
// Stands for the market maker, which would need a connection to the exchange.
constexpr ParticipantId kSelf = kFirstQuoter;
constexpr ParticipantId kOther = kFirstQuoter + 1;
constexpr ParticipantId kAnother = kFirstQuoter + 2;

// Three expiries with 33 strikes each.
SimConfig DefaultMarket() {
  SimConfig config;
  config.world.quoters = 3;
  config.maker.vol_source = "fitted";
  return config;
}

// An exchange that trades options, and a fit path that receives its feed
// without a delay.
class Market final : public ExchangeSink {
 public:
  explicit Market(const SimConfig& config = DefaultMarket())
      : contracts_(MakeContracts(config.world)),
        surface(MakeSurface(config.world)),
        exchange_(MakeExchangeConfig(config.world), 0),
        fit_(config.maker, MakeExchangeRules(config.world), contracts_, 0) {
    SetOwnOrdersMissing(false);
  }

  void Advance(TimeNs duration) {
    const TimeNs end = now_ + duration;
    while (true) {
      const TimeNs next = std::min(exchange_.NextTimer(), fit_.NextTimer());
      if (next > end) break;
      now_ = std::max(now_, next);
      if (exchange_.NextTimer() <= now_) {
        exchange_.OnTimer(now_, *this);
      } else {
        fit_.OnTimer(now_, *this);
      }
    }
    now_ = end;
  }

  // Lets time pass without calling the fit path, as if something else were
  // first.
  void Skip(TimeNs duration) { now_ += duration; }

  // Quotes all options of these expiries around the values of `surface`.
  void Quote(ParticipantId participant, double half_spread, Qty qty = 10,
             const std::vector<std::size_t>& expiries = {0, 1, 2}) {
    std::vector<QuoteEntry> entries;
    for (std::size_t i = 1; i <= contracts_.option_count(); ++i) {
      const auto id = static_cast<InstrumentId>(i);
      const OptionContract& option = contracts_.option(id);
      if (std::ranges::count(expiries, option.expiry) == 0) continue;
      const double value =
          PriceOption(contracts_, option, surface, kFuture).value;
      const auto price = [](double units) {
        constexpr std::int32_t kTick = TickOf(Product::kOptions);
        return Price(kTick *
                     static_cast<std::int32_t>(std::lround(units / kTick)));
      };
      const Price bid = price(value - half_spread);
      entries.push_back({.instrument = id,
                         .sides = QuoteEntry::kBidBit | QuoteEntry::kAskBit,
                         .bid_price = bid,
                         .bid_qty = bid.units() > 0 ? qty : 0,
                         .ask_price = price(value + half_spread),
                         .ask_qty = qty});
    }
    const OrderId last = exchange_.book(Product::kOptions).highest_id();
    exchange_.OnQuotes(now_, participant, entries, *this);
    own_ = {.first = last + 1,
            .last = exchange_.book(Product::kOptions).highest_id()};
  }

  // The orders of the last call of Quote() are the market maker's own.
  void TellOwnOrders() { fit_.OnOwnOrders(own_); }
  void Restart() { exchange_.Restart(now_, *this); }
  void SetOwnOrdersMissing(bool are_missing) {
    fit_.SetOwnOrdersMissing(now_, are_missing);
  }

  [[nodiscard]] TimeNs now() const { return now_; }
  [[nodiscard]] const Contracts& contracts() const { return contracts_; }
  [[nodiscard]] const FitPath& fit() const { return fit_; }
  // The points of all expiries.
  [[nodiscard]] std::vector<double> Inputs() const {
    std::vector<double> numbers;
    for (std::size_t i = 0; i < contracts_.expiries().size(); ++i) {
      const FitInputs::Expiry& expiry = fit_.inputs().expiry(i);
      numbers.push_back(expiry.future);
      for (const SviPoint& point : expiry.points) {
        numbers.push_back(point.k);
        numbers.push_back(point.variance);
      }
    }
    return numbers;
  }

  // ExchangeSink
  std::size_t Send(ConnectionId /*connection*/,
                   std::span<const std::byte> bytes) override {
    return bytes.size();
  }
  void Close(ConnectionId /*connection*/) override {}
  void SendPacket(Product channel, FeedStream stream,
                  std::span<const std::byte> packet) override {
    if (channel == Product::kOptions && !loses_feed)
      fit_.OnFeedPacket(now_, stream, packet, *this);
  }
  // Of the exchange and of the fit path
  void Journal(const Record& record) override {
    if (record.type == RecordType::kFitDone)
      fits.push_back({record.time, BodyOf<FitDone>(record), {}});
    if (record.type == RecordType::kFitPoint)
      fits.back().points.push_back(BodyOf<FitPoint>(record));
  }
  void SendSurface(const SurfaceUpdate& update) { updates.push_back(update); }

  struct Fit {
    TimeNs time = 0;
    FitDone result;
    std::vector<FitPoint> points;
  };

 private:
  Contracts contracts_;

 public:
  VolSurface surface;
  bool loses_feed = false;
  std::vector<Fit> fits;
  std::vector<SurfaceUpdate> updates;

 private:
  TimeNs now_ = 0;
  OwnOrders own_;
  Exchange exchange_;
  FitPath fit_;
};

std::vector<TimeNs> TimesOf(const std::vector<Market::Fit>& fits,
                            std::size_t expiry) {
  std::vector<TimeNs> times;
  for (const Market::Fit& fit : fits)
    if (fit.result.expiry == expiry) times.push_back(fit.time);
  return times;
}

std::vector<FitOutcome> OutcomesOf(const std::vector<Market::Fit>& fits) {
  std::vector<FitOutcome> outcomes;
  outcomes.reserve(fits.size());
  for (const Market::Fit& fit : fits) outcomes.push_back(fit.result.outcome);
  return outcomes;
}

// The largest difference between two volatilities at the strikes of an expiry.
double LargestError(const Contracts& contracts, const VolSurface& a,
                    const VolSurface& b, std::size_t expiry) {
  double largest = 0;
  for (std::size_t i = 1; i <= contracts.option_count(); ++i) {
    const OptionContract& option =
        contracts.option(static_cast<InstrumentId>(i));
    if (option.expiry != expiry) continue;
    const double years = contracts.expiries()[expiry].years;
    const double k = std::log(option.strike.units() / kFuture);
    largest = std::max(
        largest, std::abs(std::sqrt(a.Variance(expiry, years, k) / years) -
                          std::sqrt(b.Variance(expiry, years, k) / years)));
  }
  return largest;
}

TEST(FitPath, FindsTheVolatility) {
  Market market;
  market.Quote(kOther, 120);
  market.Advance(kFirstRound);
  EXPECT_THAT(OutcomesOf(market.fits),
              ElementsAre(FitOutcome::kAccepted, FitOutcome::kAccepted,
                          FitOutcome::kAccepted));
  ASSERT_EQ(market.updates.size(), 1u);
  for (std::size_t expiry = 0; expiry < 3; ++expiry) {
    EXPECT_NEAR(market.fit().inputs().expiry(expiry).future, kFuture, 10);
    // Prices are whole ticks, which costs a little.
    EXPECT_LT(LargestError(market.contracts(), market.updates[0].surface,
                           market.surface, expiry),
              0.002);
  }
}

TEST(FitPath, RecordsThePointsOfEachFit) {
  Market market;
  market.Quote(kOther, 120);
  market.Advance(kFirstRound);
  ASSERT_EQ(market.fits.size(), 3u);
  for (std::size_t expiry = 0; expiry < 3; ++expiry) {
    const Market::Fit& fit = market.fits[expiry];
    const auto& used = market.fit().inputs().expiry(expiry).points;
    ASSERT_GT(used.size(), 0u);
    ASSERT_EQ(fit.points.size(), used.size());
    EXPECT_EQ(fit.result.options, used.size());
    for (std::size_t i = 0; i < used.size(); ++i) {
      EXPECT_EQ(fit.points[i].expiry, expiry);
      EXPECT_EQ(fit.points[i].k, used[i].k);
      EXPECT_EQ(fit.points[i].variance, used[i].variance);
      EXPECT_EQ(fit.points[i].weight, used[i].weight);
    }
  }
}

TEST(FitPath, FitsOnSchedule) {
  Market market;
  market.Quote(kOther, 120);
  market.Advance(3 * kRound);
  EXPECT_THAT(
      TimesOf(market.fits, 0),
      ElementsAre(kFirstRound, kFirstRound + kRound, kFirstRound + 2 * kRound));
  EXPECT_THAT(TimesOf(market.fits, 2), TimesOf(market.fits, 0));

  // New quotes 2 ms before the next fit: it waits for these. An order may
  // settle a little late.
  constexpr TimeNs kTolerance = kSettleTime / 64 + 1;
  market.Advance(kFirstRound - 2 * kMillisecond);
  const TimeNs quoted = market.now();
  // The exchange keeps orders whose price does not change.
  market.Quote(kOther, 130);
  market.Advance(kRound / 2);
  ASSERT_EQ(TimesOf(market.fits, 0).size(), 4u);
  EXPECT_GE(TimesOf(market.fits, 0)[3], quoted + kSettleTime);
  EXPECT_LE(TimesOf(market.fits, 0)[3], quoted + kSettleTime + kTolerance);
  EXPECT_THAT(OutcomesOf(market.fits), Each(FitOutcome::kAccepted));

  // New quotes every 4 ms: it gives up when it has tried again 5 times.
  market.Advance(kRound / 2);
  market.fits.clear();
  market.updates.clear();
  const TimeNs start = market.now();
  for (int i = 0; market.now() < start + kRound; ++i) {
    market.Quote(kOther, i % 2 == 0 ? 120 : 130);
    market.Advance(4 * kMillisecond);
  }
  EXPECT_THAT(OutcomesOf(market.fits), ElementsAre(FitOutcome::kTooFewOptions,
                                                   FitOutcome::kTooFewOptions,
                                                   FitOutcome::kTooFewOptions));
  // The first try sees the first quotes, and the last one the fifth.
  const TimeNs last = start + 16 * kMillisecond + kSettleTime;
  EXPECT_GE(market.fits[0].time, last);
  EXPECT_LE(market.fits[0].time, last + kTolerance);
  EXPECT_THAT(market.updates, IsEmpty());
}

TEST(FitPath, WaitsForACompleteBook) {
  Market market;
  market.Quote(kOther, 120);
  market.Advance(kFirstRound + kMillisecond);
  market.loses_feed = true;
  market.Quote(kOther, 130);
  // Until then, the feed is silent. Then it has a gap until a snapshot comes.
  market.Advance(kRound + 10 * kMillisecond);
  EXPECT_EQ(TimesOf(market.fits, 0).size(), 1u);
  market.loses_feed = false;
  market.Advance(kMillisecond);
  EXPECT_EQ(TimesOf(market.fits, 0).size(), 1u);
  market.Advance(60 * kMillisecond);
  EXPECT_EQ(TimesOf(market.fits, 0).size(), 2u);
  EXPECT_THAT(OutcomesOf(market.fits), Each(FitOutcome::kAccepted));
}

TEST(FitPath, RejectedFitKeepsLastCurve) {
  Market market;
  // Nothing for the last expiry, so the surface is not complete.
  market.Quote(kOther, 120, 10, {0, 1});
  market.Advance(kFirstRound);
  EXPECT_THAT(OutcomesOf(market.fits),
              ElementsAre(FitOutcome::kAccepted, FitOutcome::kAccepted,
                          FitOutcome::kTooFewOptions));
  EXPECT_THAT(market.updates, IsEmpty());
  market.Quote(kOther, 120, 10, {2});
  market.Advance(kRound);
  ASSERT_EQ(market.updates.size(), 1u);
  const SurfaceUpdate before = market.updates[0];
  EXPECT_THAT(std::span(before.good_until).first(3),
              Each(market.now() + 2 * kSecond));

  // Now the options of the second expiry are cheaper than those of the first.
  market.surface.curves[1] = Scale(market.surface.curves[1], 0.25);
  market.surface.curves[2] = Scale(market.surface.curves[2], 1.02);
  market.Quote(kOther, 120);
  market.fits.clear();
  market.Advance(kRound);
  EXPECT_THAT(OutcomesOf(market.fits),
              ElementsAre(FitOutcome::kAccepted, FitOutcome::kCalendarArbitrage,
                          FitOutcome::kAccepted));
  ASSERT_EQ(market.updates.size(), 2u);
  const SurfaceUpdate& after = market.updates[1];
  EXPECT_EQ(LargestError(market.contracts(), after.surface, before.surface, 1),
            0);
  EXPECT_GT(LargestError(market.contracts(), after.surface, before.surface, 2),
            0.001);
  EXPECT_THAT(after.good_until,
              ElementsAre(market.now() + 2 * kSecond, before.good_until[1],
                          market.now() + 2 * kSecond, testing::_));
}

// With prices 600 units apart, which is the limit, cheap options have no bid.
TEST(FitInputs, UsesTheOptionsOutOfTheMoney) {
  constexpr double kHalfSpread = 300;
  Market market;
  for (SviCurve& curve : market.surface.curves) curve = Scale(curve, 0.5);
  market.Quote(kOther, kHalfSpread);
  market.Advance(kFirstRound);
  std::size_t count = 0;
  for (std::size_t expiry = 0; expiry < 3; ++expiry) {
    std::vector<double> expected;
    for (std::size_t i = 1; i <= market.contracts().option_count(); ++i) {
      const OptionContract& option =
          market.contracts().option(static_cast<InstrumentId>(i));
      const double strike = option.strike.units();
      const double value =
          PriceOption(market.contracts(), option, market.surface, kFuture)
              .value;
      if (option.expiry == expiry &&
          (option.type == OptionType::kCall) == (strike > kFuture) &&
          std::lround((value - kHalfSpread) / 10) > 0) {
        expected.push_back(strike);
      }
    }
    const FitInputs::Expiry& inputs = market.fit().inputs().expiry(expiry);
    std::vector<double> strikes;
    strikes.reserve(inputs.points.size());
    for (const SviPoint& point : inputs.points)
      strikes.push_back(inputs.future * std::exp(point.k));
    EXPECT_THAT(strikes,
                testing::Pointwise(testing::DoubleNear(0.001), expected));
    count += strikes.size();
  }
  EXPECT_LT(count, 99u);
  EXPECT_GT(count, 50u);
}

TEST(FitInputs, IgnoresPricesThatAreFarApart) {
  Market market;
  market.Quote(kOther, 310);
  market.Advance(kFirstRound);
  EXPECT_THAT(market.Inputs(), ElementsAre(0, 0, 0));
}

TEST(Svi, RejectsArbitrage) {
  struct Case {
    const char* name;
    std::size_t expiry;
    SviCurve curve;
    FitOutcome outcome;
  };
  const VolSurface good = MakeSurface(DefaultMarket().world);
  const std::vector<Case> cases = {
      {"none", 1, good.curves[1], FitOutcome::kAccepted},
      {"below the earlier expiry", 1, Scale(good.curves[1], 0.3),
       FitOutcome::kCalendarArbitrage},
      {"above the later expiry", 1, Scale(good.curves[1], 2.5),
       FitOutcome::kCalendarArbitrage},
      // Its lowest point is far from the future's price and too sharp.
      {"butterfly", 1,
       SviCurve{.a = 0.003, .b = 0.06, .rho = 0, .m = 0.1, .sigma = 0.01},
       FitOutcome::kButterflyArbitrage}};
  for (const Case& c : cases) {
    SCOPED_TRACE(c.name);
    Market market;
    market.Quote(kOther, 120);
    market.Advance(kFirstRound);
    market.surface.curves[c.expiry] = c.curve;
    market.Quote(kOther, 120, 10, {c.expiry});
    market.fits.clear();
    market.Advance(kRound);
    ASSERT_EQ(market.fits.size(), 3u);
    EXPECT_EQ(market.fits[c.expiry].result.outcome, c.outcome);
    EXPECT_EQ(market.fits[0].result.outcome, FitOutcome::kAccepted);
  }
}

// Without own quotes, with others around the same values, and with others
// around different ones, always for the same quotes of the others.
TEST(FitPath, IgnoresOwnQuotes) {
  std::vector<std::vector<double>> inputs;
  for (int variant = 0; variant < 4; ++variant) {
    Market market;
    market.Quote(kOther, 120);
    market.Quote(kAnother, 130);
    const VolSurface truth = market.surface;
    for (int i = 0; variant > 0 && i < 3; ++i) {
      if (variant == 3) market.surface.factor = 1.02;
      market.Quote(kSelf, 60, variant == 2 ? 20 : 10);
      market.TellOwnOrders();
      market.Advance(3 * kMillisecond);
      market.surface.factor = 1;
      market.Quote(kSelf, 65);
      market.TellOwnOrders();
      market.Advance(3 * kMillisecond);
    }
    market.surface = truth;
    market.Advance(kFirstRound - market.now());
    ASSERT_EQ(market.fits.size(), 3u);
    EXPECT_THAT(OutcomesOf(market.fits), Each(FitOutcome::kAccepted));
    EXPECT_EQ(market.fits[2].result.doubtful_fits, 0u);
    inputs.push_back(market.Inputs());
  }
  for (std::size_t i = 1; i < inputs.size(); ++i)
    EXPECT_EQ(inputs[i], inputs[0]) << "variant " << i;
}

// An own quote that nobody has confirmed yet is not used either, unless the
// confirmation takes longer than the settle time.
TEST(FitPath, CountsDoubtfulFits) {
  Market market;
  market.Quote(kOther, 120);
  market.Advance(kFirstRound - 3 * kMillisecond);
  market.Quote(kSelf, 60);
  market.Advance(4 * kMillisecond);
  const std::vector<double> inputs = market.Inputs();
  market.TellOwnOrders();
  market.Advance(kRound);
  ASSERT_EQ(market.fits.size(), 6u);
  EXPECT_EQ(market.fits[5].result.doubtful_fits, 0u);
  EXPECT_EQ(market.Inputs(), inputs);

  // Whole ticks, but another middle.
  market.Quote(kSelf, 65);
  market.Advance(kRound);
  EXPECT_NE(market.Inputs(), inputs);
  market.TellOwnOrders();
  market.Advance(kRound);
  ASSERT_EQ(market.fits.size(), 12u);
  EXPECT_EQ(market.fits[8].result.doubtful_fits, 0u);
  EXPECT_EQ(market.fits[11].result.doubtful_fits, 1u);
  EXPECT_EQ(market.Inputs(), inputs);
}

TEST(FitPath, StartsAgainInANewEpoch) {
  Market market;
  market.Quote(kSelf, 60);
  market.TellOwnOrders();
  market.Quote(kOther, 120);
  market.Advance(kFirstRound);
  const std::vector<double> inputs = market.Inputs();
  market.Restart();
  market.Quote(kOther, 120);
  market.Quote(kSelf, 60);
  market.Advance(2 * kMillisecond);
  market.TellOwnOrders();
  market.Advance(kRound);
  EXPECT_THAT(OutcomesOf(market.fits), Each(FitOutcome::kAccepted));
  EXPECT_EQ(market.fits.size(), 6u);
  EXPECT_EQ(market.Inputs(), inputs);
  EXPECT_EQ(market.fits[5].result.doubtful_fits, 0u);
}

TEST(FitPath, WaitsForTheOwnOrdersThatAreMissing) {
  Market market;
  market.Quote(kOther, 120);
  market.SetOwnOrdersMissing(true);
  market.Advance(kFirstRound + kRound);
  EXPECT_THAT(market.fits, IsEmpty());
  market.SetOwnOrdersMissing(false);
  market.Advance(kRound / 2);
  EXPECT_EQ(market.fits.size(), 3u);
}

// The market maker has started again. Its new logon has deleted its old quotes,
// but their deletion reaches the fit path later than the news of the logon.
TEST(FitPath, IgnoresTheOrdersOfAnEarlierSession) {
  Market market;
  market.Quote(kOther, 120);
  market.Advance(kFirstRound);
  const std::vector<double> inputs = market.Inputs();
  market.Quote(kSelf, 65);
  market.SetOwnOrdersMissing(true);
  market.Advance(kRound);
  EXPECT_EQ(market.fits.size(), 3u);
  market.SetOwnOrdersMissing(false);
  market.Advance(kSettleTime / 2);
  market.Quote(kSelf, 65, 0);
  market.Advance(kSettleTime);
  EXPECT_EQ(market.fits.size(), 6u);
  EXPECT_EQ(market.Inputs(), inputs);
}

TEST(FitPath, CountsDoubtWhenOrdersStayUnknown) {
  Market market;
  market.Quote(kOther, 120);
  market.Quote(kSelf, 65);
  market.Advance(kFirstRound);
  ASSERT_EQ(market.fits.size(), 3u);
  market.SetOwnOrdersMissing(true);
  market.SetOwnOrdersMissing(false);
  market.Advance(kRound);
  ASSERT_EQ(market.fits.size(), 6u);
  EXPECT_EQ(market.fits[5].result.doubtful_fits, 1u);
}

// A round is due when the first packet of a transaction arrives.
TEST(FitPath, WaitsForTheEndOfATransaction) {
  Market market;
  market.Quote(kOther, 120);
  market.Advance(kFirstRound - 1);
  market.Skip(1);
  const std::uint64_t before = market.fit().feed().next_seq();
  market.Quote(kAnother, 90);
  const std::uint64_t after = market.fit().feed().next_seq();
  ASSERT_GT(after, before + 1);
  ASSERT_EQ(market.fits.size(), 3u);
  EXPECT_EQ(market.fits[0].result.packet, after - 1);
}

// Compares with a list of all orders and their times.
void CompareAges(TimeNs settle_time, std::uint64_t seed) {
  Random random(seed, 0, 0);
  OrderAges ages(settle_time);
  std::map<OrderId, TimeNs> known;
  TimeNs now = 0;
  OrderId highest = 0;
  const TimeNs step = settle_time / 64 + 1;
  for (int i = 0; i < 400; ++i) {
    now += random.Index(random.Index(2) == 0 ? step : settle_time / 4 + 1);
    if (random.Index(3) > 0) {
      const auto more = static_cast<OrderId>(1 + random.Index(3));
      for (OrderId id = highest + 1; id <= highest + more; ++id)
        known[id] = now;
      highest += more;
      ages.Update(now, highest);
    }
    const OrderId settled = ages.SettledAt(now);
    for (const auto& [id, time] : known) {
      if (id <= settled) {
        ASSERT_LE(time + settle_time, now);
        continue;
      }
      const TimeNs when = ages.WhenSettled(id);
      ASSERT_GT(when, now);
      ASSERT_GE(when, time + settle_time);
      ASSERT_LE(when, time + settle_time + step);
    }
  }
}

TEST(OrderAges, AgreeWithAList) {
  for (const TimeNs settle_time : {TimeNs{1}, TimeNs{100}, 5 * kMillisecond}) {
    ForEachSeed(100, [settle_time](std::uint64_t seed) {
      CompareAges(settle_time, seed);
    });
  }
}

TEST(OwnOrderSet, KnowsWhatIsStillThere) {
  OwnOrderSet own;
  own.Add({.first = 5, .last = 7});
  own.Add({.first = 9, .last = 9});
  own.Add({.first = 20, .last = 21});
  const auto found = [&own] {
    std::vector<OrderId> ids;
    for (OrderId id = 1; id <= 25; ++id)
      if (own.Find(id)) ids.push_back(id);
    return ids;
  };
  EXPECT_THAT(found(), ElementsAre(5, 6, 7, 9, 20, 21));
  own.RemoveGone(25);
  EXPECT_TRUE(own.Find(6));
  // The last ones have not reached the book yet.
  own.RemoveGone(19);
  EXPECT_THAT(found(), ElementsAre(5, 6, 7, 20, 21));
}

TEST(OwnOrderSet, TakesTooManyRatherThanTooFew) {
  OwnOrderSet own;
  constexpr OrderId kCount = OwnOrderSet::kMaxRanges + 10;
  for (OrderId i = 1; i <= kCount; ++i)
    own.Add({.first = 10 * i, .last = 10 * i});
  for (OrderId i = 1; i <= kCount; ++i) ASSERT_TRUE(own.Find(10 * i));
  EXPECT_FALSE(own.Find(15));
  EXPECT_TRUE(own.Find(10 * kCount - 5));
}

}  // namespace
}  // namespace strikeline
