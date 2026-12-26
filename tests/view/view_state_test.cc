#include "view/view_state.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "apps/scenario.h"
#include "base/time.h"
#include "base/types.h"
#include "exchange/exchange_config.h"
#include "feed/feed_handler.h"
#include "journal/journal.h"
#include "journal/records.h"
#include "maker/hot_path.h"
#include "pricing/contracts.h"
#include "protocol/order_messages.h"
#include "sim/maker_client.h"
#include "sim/results.h"
#include "sim/sim_config.h"
#include "sim/simulator.h"
#include "view/live_merge.h"
#include "view/setup.h"
#include "world/world_config.h"

namespace strikeline {
namespace {

struct RecordedRun {
  SimConfig config;
  std::vector<Record> records;
  MakerResults results;
};

RecordedRun Simulate(const std::string& scenario,
                     const std::vector<std::string>& settings) {
  SimInput input = ReadScenario(SL_SOURCE_DIR "/" + scenario, settings);
  AddDrawnFaults(input);
  MakerClient client(input.config);
  Simulator simulator(input, client);
  simulator.Run();
  EXPECT_FALSE(simulator.violation());
  RecordedRun run{.config = input.config, .records = {}, .results = {}};
  const auto journal = JournalReader::Open(simulator.journal());
  if (!journal) return run;
  for (std::size_t i = 0; i < journal->size(); ++i)
    run.records.push_back((*journal)[i]);
  run.results = ComputeResults(input.config, *journal);
  return run;
}

// With the fourth seed.
RecordedRun Simulate(const std::string& scenario, const std::string& profile,
                     int seconds) {
  return Simulate("scenarios/" + scenario + ".ini",
                  {"world.seed=4", "sim.profile=" + profile,
                   "world.duration=" + std::to_string(seconds) + "s"});
}

ViewedRun MakeRun(const RecordedRun& recorded) {
  ViewedRun run(recorded.config);
  for (const Record& record : recorded.records) run.Add(record);
  EXPECT_EQ(run.left_out(), 0);
  return run;
}

const RecordedRun& RoughRun() {
  static const RecordedRun* const kRun =
      new RecordedRun(Simulate("stress", "hostile", 3));
  return *kRun;
}

TEST(View, SeekEqualsPlay) {
  const RecordedRun& run = RoughRun();
  ASSERT_GT(run.records.size(), 10'000u);
  std::mt19937_64 random(1);
  // Times of records, times between them, and the ends.
  std::vector<TimeNs> times = {0, run.config.world.duration};
  for (int i = 0; i < 60; ++i) {
    const TimeNs time = run.records[random() % run.records.size()].time;
    times.push_back(time);
    times.push_back(time + static_cast<TimeNs>(random() % kMillisecond));
  }
  std::vector<TimeNs> ascending = times;
  std::ranges::sort(ascending);
  std::map<TimeNs, ViewState> played;
  ViewedRun player = MakeRun(run);
  for (const TimeNs time : ascending)
    played.insert_or_assign(time, player.StateAt(time));
  // In any order, so also backwards.
  ViewedRun seeker = MakeRun(run);
  for (const TimeNs time : times) {
    EXPECT_EQ(seeker.StateAt(time), played.at(time)) << time;
  }
}

TEST(View, MatchesSummary) {
  for (const RecordedRun& run : {RoughRun(), Simulate("default", "lossy", 5)}) {
    EXPECT_GT(run.results.ordinary_trades, 0);
    EXPECT_EQ(MakeRun(run).StateAt(run.config.world.duration).results,
              run.results);
  }
}

TEST(View, KnowsTheBudgetBetweenRecords) {
  const RecordedRun& run = RoughRun();
  RunObserver observer(run.config);
  int decisions = 0;
  bool is_known = false;
  for (const Record& record : run.records) {
    if (record.type == RecordType::kPolicyRun && is_known) {
      const auto policy = BodyOf<PolicyRun>(record);
      EXPECT_EQ(observer.StateAt(record.time).available, policy.available)
          << record.time;
      ++decisions;
    }
    // After a logon, the first of these shows how many the exchange counts.
    if (record.type == RecordType::kConnectionChange) is_known = false;
    if (record.type == RecordType::kRequestSent ||
        record.type == RecordType::kPolicyRun) {
      is_known = true;
    }
    observer.OnRecord(record);
  }
  EXPECT_GT(decisions, 50);
}

// At a logon, the exchange says how many requests count, but only the market
// maker hears that.
TEST(View, TakesTheBudgetFromTheMarketMaker) {
  const SimConfig config;
  RunObserver observer(config);
  EXPECT_EQ(observer.StateAt(0).available, 25u);
  observer.OnRecord(
      MakeRecord(10, Actor::kHotPath, RequestSent{.seq = 1, .available = 7}));
  EXPECT_EQ(observer.StateAt(10).available, 7u);
  EXPECT_EQ(observer.StateAt(2 * kSecond).available, 25u);
  observer.OnRecord(
      MakeRecord(2 * kSecond, Actor::kHotPath, PolicyRun{.available = 4}));
  EXPECT_EQ(observer.StateAt(2 * kSecond).available, 4u);
  // 200 us before messages become available. No error of the clock is as large.
  const TimeNs early = 2 * kSecond + config.world.throttle_window +
                       config.maker.jitter_allowance - 200 * kMicrosecond;
  observer.OnRecord(
      MakeRecord(early, Actor::kHotPath, PolicyRun{.available = 25}));
  EXPECT_EQ(observer.StateAt(early).available, 25u);
}

TEST(View, HistoryAgreesWithTheStates) {
  const RecordedRun& run = RoughRun();
  HistoryObserver observer(run.config);
  std::int64_t matches = 0;
  for (const Record& record : run.records) observer.OnRecord(record);
  const History& history = observer.history();
  ViewedRun player = MakeRun(run);
  // Until the next change, the number stays the same.
  for (std::size_t i = 0; i + 1 < history.budget.size(); i += 7) {
    const History::Budget& budget = history.budget[i];
    const TimeNs end = history.budget[i + 1].time;
    if (budget.time == end) continue;
    EXPECT_EQ(player.StateAt(budget.time).available, budget.available)
        << budget.time;
    EXPECT_EQ(player.StateAt(end - 1).available, budget.available) << end;
    ++matches;
  }
  EXPECT_GT(matches, 20);
  EXPECT_EQ(std::ssize(history.hits), run.results.sniper_trades);
  EXPECT_EQ(std::ssize(history.gaps), run.results.gaps);
  EXPECT_GT(history.deletions.size(), 0u);
  EXPECT_GT(history.moves.size(), 0u);
  EXPECT_TRUE(std::ranges::is_sorted(history.moves));
}

TEST(View, BeginsWithThePriceOfTheFuture) {
  ViewedRun run{SimConfig{}};
  run.Add(MakeRecord(5, Actor::kWorld, SurfaceChange{.factor = 1.1}));
  EXPECT_EQ(run.left_out(), 1);
  run.Add(
      MakeRecord(5, Actor::kWorld, FutureMove{.new_value = Price(500'000)}));
  run.Add(MakeRecord(6, Actor::kWorld, SurfaceChange{.factor = 1.1}));
  EXPECT_EQ(run.left_out(), 1);
  EXPECT_EQ(run.StateAt(6).surface.factor, 1.1);
}

// One option from its first quote to a trade with a sniper.
TEST(View, ShowsTheStateOfAQuote) {
  const SimConfig config;
  RunObserver observer(config);
  constexpr InstrumentId kOption = 19;  // a call
  constexpr ParticipantId kSniper = 5;
  const auto state = [&](TimeNs now) {
    return observer.StateAt(now).quotes[kOption - 1][IndexOf(Side::kAsk)].state;
  };
  const auto world = [&](TimeNs time, const auto& body) {
    observer.OnRecord(MakeRecord(time, Actor::kExchange, body));
  };
  const auto maker = [&](TimeNs time, const auto& body) {
    observer.OnRecord(MakeRecord(time, Actor::kHotPath, body));
  };
  const auto send = [&](TimeNs time, std::uint32_t seq, MessageType type) {
    if (type == MessageType::kMassQuote) {
      maker(time, QuoteSent{.seq = seq,
                            .ask_price = Price(30'000),
                            .ask_qty = 5,
                            .instrument = kOption,
                            .sides = QuoteEntry::kAskBit});
    }
    maker(time, RequestSent{.seq = seq,
                            .message_type = static_cast<std::uint8_t>(type)});
  };
  const auto quote = [&](TimeNs time, OrderId id, Price price) {
    world(time, QuoteChange{.order_id = id,
                            .participant = kMaker,
                            .price = price,
                            .open_qty = id == 0 ? 0 : 5,
                            .instrument = kOption,
                            .side = Side::kAsk});
  };
  const auto handle = [&](TimeNs time, std::uint32_t seq) {
    world(time, RequestHandled{.participant = kMaker, .seq = seq});
  };

  world(1, FutureMove{.new_value = Price(500'000)});
  EXPECT_EQ(state(2), QuoteState::kEmpty);
  send(10, 1, MessageType::kMassQuote);
  EXPECT_EQ(state(11), QuoteState::kEmpty);
  handle(20, 1);
  quote(20, 7, Price(30'000));
  EXPECT_EQ(state(20), QuoteState::kFresh);
  // The value of a call rises above the price.
  world(30, FutureMove{.new_value = Price(560'000)});
  EXPECT_EQ(state(30), QuoteState::kStale);
  send(40, 2, MessageType::kMassQuote);
  EXPECT_EQ(state(40), QuoteState::kReplacing);
  world(50, MatchMade{.resting_participant = kMaker,
                      .incoming_participant = kSniper,
                      .price = Price(30'000),
                      .qty = 5,
                      .instrument = kOption,
                      .incoming_side = Side::kBid});
  quote(50, 0, Price(0));
  EXPECT_EQ(state(50), QuoteState::kHit);
  EXPECT_EQ(state(50 + 99 * kMillisecond), QuoteState::kHit);
  EXPECT_EQ(state(50 + 100 * kMillisecond), QuoteState::kEmpty);
  // The answer to the message brings a new quote.
  handle(60, 2);
  quote(60, 8, Price(90'000));
  EXPECT_EQ(state(60), QuoteState::kFresh);
  send(70, 3, MessageType::kDeleteAllQuotes);
  EXPECT_EQ(state(70), QuoteState::kReplacing);
}

// The records name only gaps and snapshots.
TEST(View, KnowsWhenAReceiverHasABook) {
  RunObserver observer(SimConfig{});
  TimeNs now = 0;
  const auto see = [&](const auto& body) {
    observer.OnRecord(MakeRecord(++now, Actor::kHotPath, body));
    return observer.StateAt(now).feeds[0];
  };
  const auto arrive = [&](std::uint64_t seq) {
    return see(PacketReceived{.seq = seq, .channel = Product::kFuture});
  };
  EXPECT_EQ(observer.StateAt(0).feeds[0].state, FeedState::kWaiting);
  EXPECT_EQ(arrive(1).state, FeedState::kInSync);
  EXPECT_EQ(arrive(2).first_arrivals[0], 2);
  // A new process of the exchange counts from 1 again. A packet of the old one
  // may still be on its way.
  EXPECT_EQ(see(EpochStarted{}).state, FeedState::kWaiting);
  EXPECT_EQ(arrive(3).state, FeedState::kWaiting);
  EXPECT_EQ(arrive(1).state, FeedState::kInSync);
  EXPECT_EQ(arrive(2).first_arrivals[0], 5);
  // Or its first packets get lost, and a snapshot replaces them.
  EXPECT_EQ(see(EpochStarted{}).state, FeedState::kWaiting);
  EXPECT_EQ(
      see(SnapshotInstalled{.next_seq = 2, .channel = Product::kFuture}).state,
      FeedState::kInSync);
  EXPECT_EQ(arrive(2).first_arrivals[0], 6);
}

TEST(View, CountsWhichLineIsFirst) {
  RunObserver observer(SimConfig{});
  TimeNs now = 0;
  const auto arrive = [&](std::uint64_t seq, std::uint8_t stream) {
    observer.OnRecord(MakeRecord(
        ++now, Actor::kHotPath,
        PacketReceived{
            .seq = seq, .channel = Product::kFuture, .stream = stream}));
  };
  arrive(1, 0);
  arrive(1, 1);
  arrive(2, 1);
  arrive(2, 0);
  arrive(4, 0);  // 3 is missing on line A
  arrive(3, 1);
  arrive(3, 1);
  arrive(4, 1);
  EXPECT_THAT(observer.StateAt(now).feeds[0].first_arrivals,
              ::testing::ElementsAre(2, 2));
}

// The two journals of a live run, made from a simulated one.
struct LiveFiles {
  std::vector<Record> world;
  std::vector<Record> maker;
  std::vector<Record> merged;  // with the true times
};

constexpr TimeNs kStart = 300 * kMillisecond;  // of the market maker's clock

LiveFiles MakeLiveFiles(const RecordedRun& run) {
  LiveFiles files;
  // The recorder of the market maker takes turns between its two threads.
  std::vector<Record> fits;
  TimeNs turn = 0;
  for (Record record : run.records) {
    if (record.actor == Actor::kWorld || record.actor == Actor::kExchange) {
      files.world.push_back(record);
      files.merged.push_back(record);
      continue;
    }
    if (record.time < kStart) continue;
    files.merged.push_back(record);
    // 8 millionths faster.
    record.time += record.time / 125'000 - kStart;
    if (record.time > turn) {
      files.maker.insert(files.maker.end(), fits.begin(), fits.end());
      fits.clear();
      turn = record.time + kMillisecond;
    }
    (record.actor == Actor::kFitPath ? fits : files.maker).push_back(record);
  }
  files.maker.insert(files.maker.end(), fits.begin(), fits.end());
  return files;
}

std::vector<Record> Merge(const LiveFiles& files, std::size_t piece) {
  LiveMerge merge;
  std::vector<Record> merged;
  // The pieces are shares of each file, so both reach the same time together.
  const std::size_t pieces =
      std::max(files.world.size(), files.maker.size()) / piece + 1;
  for (std::size_t i = 0; i < pieces; ++i) {
    const auto part = [&](const std::vector<Record>& file, auto add) {
      for (std::size_t j = file.size() * i / pieces;
           j < file.size() * (i + 1) / pieces; ++j)
        add(file[j]);
    };
    part(files.maker, [&](const Record& record) { merge.AddMaker(record); });
    part(files.world, [&](const Record& record) { merge.AddWorld(record); });
    const std::vector<Record> more = merge.Take(i + 1 == pieces);
    merged.insert(merged.end(), more.begin(), more.end());
  }
  return merged;
}

bool AreEqual(const std::vector<Record>& a, const std::vector<Record>& b) {
  return std::ranges::equal(a, b, [](const Record& x, const Record& y) {
    return x.time == y.time && x.type == y.type && x.actor == y.actor &&
           x.number == y.number && x.body == y.body;
  });
}

TEST(LiveMerge, FindsTheOrderOfTwoClocks) {
  const RecordedRun run = Simulate("stress", "lossy", 5);
  const LiveFiles files = MakeLiveFiles(run);
  const std::vector<Record> merged = Merge(files, 1'000'000);
  ASSERT_EQ(merged.size(), files.merged.size());
  EXPECT_TRUE(std::ranges::is_sorted(merged, {}, &Record::time));
  // The fastest packet needs a little over 10 us.
  std::map<std::pair<Actor, std::uint32_t>, TimeNs> times;
  for (const Record& record : files.merged)
    times[{record.actor, record.number}] = record.time;
  for (const Record& record : merged) {
    const TimeNs early = times.at({record.actor, record.number}) - record.time;
    if (record.actor == Actor::kWorld || record.actor == Actor::kExchange) {
      EXPECT_EQ(early, 0);
    } else {
      EXPECT_GE(early, 0) << Describe(record);
      // The first packets may all have been slow ones.
      if (record.time > kStart + 100 * kMillisecond) {
        EXPECT_LE(early, 13 * kMicrosecond) << Describe(record);
      }
    }
  }
}

TEST(LiveMerge, GrowingFilesGiveTheSame) {
  const RecordedRun run = Simulate("stress", "lossy", 3);
  const LiveFiles files = MakeLiveFiles(run);
  const std::vector<Record> whole = Merge(files, 1'000'000);
  EXPECT_TRUE(AreEqual(Merge(files, 100), whole));
  EXPECT_TRUE(AreEqual(Merge(files, 3'777), whole));
}

TEST(LiveMerge, BeginsWithTheWorld) {
  LiveMerge merge;
  // The market maker has waited for 5 s of its clock.
  merge.AddMaker(MakeRecord(0, Actor::kHotPath, MakerStateChange{.state = 1}));
  merge.AddMaker(MakeRecord(5 * kSecond, Actor::kHotPath, PolicyRun{}));
  EXPECT_TRUE(merge.Take(false).empty());
  merge.AddWorld(MakeRecord(3, Actor::kWorld, FutureMove{}));
  const std::vector<Record> merged = merge.Take(true);
  ASSERT_EQ(merged.size(), 3u);
  EXPECT_EQ(merged.front().type, RecordType::kFutureMove);
  EXPECT_TRUE(std::ranges::is_sorted(merged, {}, &Record::time));
}

// The market maker often sends in the moment in which a message becomes
// available, so a small error of the clock changes the number.
TEST(LiveMerge, LeavesTheBudgetRight) {
  const RecordedRun run = Simulate("stress", "calm", 5);
  RunObserver observer(run.config);
  int decisions = 0;
  for (const Record& record : Merge(MakeLiveFiles(run), 1'000'000)) {
    if (record.type == RecordType::kPolicyRun &&
        record.time > kStart + kSecond) {
      const std::uint32_t available = BodyOf<PolicyRun>(record).available;
      const TimeNs soon = record.time + 20 * kMicrosecond;
      EXPECT_LE(observer.StateAt(record.time).available, available)
          << record.time;
      EXPECT_GE(observer.StateAt(soon).available, available) << record.time;
      ++decisions;
    }
    observer.OnRecord(record);
  }
  EXPECT_GT(decisions, 50);
}

TEST(LiveMerge, GoesOnAfterTheEndOfOneProgram) {
  const RecordedRun run = Simulate("default", "calm", 3);
  const LiveFiles files = MakeLiveFiles(run);
  const auto end_after = [&](std::size_t of_world, std::size_t of_maker) {
    LiveMerge merge;
    for (std::size_t i = 0; i < of_world; ++i) merge.AddWorld(files.world[i]);
    for (std::size_t i = 0; i < of_maker; ++i) merge.AddMaker(files.maker[i]);
    const std::vector<Record> merged = merge.Take(false);
    return merged.empty() ? 0 : merged.back().time;
  };
  const TimeNs end = files.merged.back().time - 1'100 * kMillisecond;
  EXPECT_GT(end_after(files.world.size(), files.maker.size() / 2), end);
  EXPECT_GT(end_after(files.world.size() / 2, files.maker.size()), end);
}

TEST(LiveMerge, OneFileAloneWaitsNoLongerThanASecond) {
  const RecordedRun run = Simulate("default", "calm", 3);
  LiveMerge merge;
  for (const Record& record : MakeLiveFiles(run).world) merge.AddWorld(record);
  const std::vector<Record> merged = merge.Take(false);
  ASSERT_FALSE(merged.empty());
  EXPECT_GT(merged.back().time, 1'900 * kMillisecond);
}

// Whatever the file holds, a record that passes the check can be shown.
TEST(View, RefusesImpossibleRecords) {
  const SimConfig config;
  const Contracts contracts = MakeContracts(config.world);
  const auto is_usable = [&](const auto& body) {
    return IsUsable(MakeRecord(5, Actor::kExchange, body), contracts, 5);
  };
  const auto last = static_cast<InstrumentId>(contracts.option_count());
  EXPECT_TRUE(is_usable(QuoteChange{.instrument = last}));
  EXPECT_FALSE(is_usable(
      QuoteChange{.instrument = static_cast<InstrumentId>(last + 1)}));
  EXPECT_FALSE(is_usable(QuoteChange{.instrument = kFutureId}));
  EXPECT_FALSE(is_usable(QuoteChange{.instrument = 1, .side = Side{2}}));
  EXPECT_TRUE(is_usable(MatchMade{.instrument = kFutureId}));
  EXPECT_FALSE(is_usable(FitDone{.expiry = 3}));
  EXPECT_FALSE(is_usable(FitPoint{.expiry = 3}));
  EXPECT_TRUE(is_usable(CurveAccepted{.a = 0.01, .sigma = 0.1, .expiry = 2}));
  EXPECT_FALSE(is_usable(CurveAccepted{.a = 0.01, .sigma = 0.1, .expiry = 3}));
  // Its variance would be negative.
  EXPECT_FALSE(is_usable(CurveAccepted{.a = -0.01, .sigma = 0.1, .expiry = 2}));
  EXPECT_FALSE(is_usable(MakerStateChange{.state = 7}));
  EXPECT_FALSE(is_usable(PacketReceived{.channel = Product{3}}));
  EXPECT_FALSE(is_usable(FutureMove{}));
  EXPECT_FALSE(
      IsUsable(MakeRecord(4, Actor::kExchange, EpochStarted{}), contracts, 5));
  for (const Record& record : RoughRun().records) {
    ASSERT_TRUE(IsUsable(record, MakeContracts(RoughRun().config.world), 0))
        << Describe(record);
  }
}

RecordedRun Simulate(const SimSetup& setup) {
  return Simulate(kSetupScenario, SettingsOf(setup));
}

double Lost(const RecordedRun& run) { return -run.results.sniper_edge; }

// What the presets say about themselves.

TEST(Presets, TheDefaultMarketShowsStaleQuotes) {
  const RecordedRun recorded = Simulate(Presets()[0].setup);
  ViewedRun run = MakeRun(recorded);
  const auto stale = [&](TimeNs time) {
    int count = 0;
    for (const auto& sides : run.StateAt(time).quotes) {
      for (const ViewState::Quote& quote : sides)
        if (quote.state == QuoteState::kStale) ++count;
    }
    return count;
  };
  // The first move of which quotes lose money.
  for (const TimeNs move : run.history().moves) {
    if (stale(move) == 0) continue;
    EXPECT_EQ(stale(move + kMillisecond), 0);
    EXPECT_LT(move, 2 * kSecond);
    return;
  }
  FAIL() << "no quote was ever stale";
}

TEST(Presets, TooFewMessagesCostMoreThanTheMarketMakerEarns) {
  const RecordedRun recorded = Simulate(Presets()[1].setup);
  EXPECT_GT(Lost(recorded), recorded.results.ordinary_edge);
  EXPECT_THAT(
      MakeRun(recorded).history().budget,
      ::testing::Contains(::testing::Field(&History::Budget::available, 0u)));
}

TEST(Presets, OneMessageInReserveSavesTheLoss) {
  const RecordedRun without = Simulate(Presets()[1].setup);
  const RecordedRun with = Simulate(Presets()[2].setup);
  EXPECT_LT(Lost(with), Lost(without) / 20);
  EXPECT_LT(with.results.live_time, without.results.live_time);
}

TEST(Presets, ADeferralHelpsAgainstAFasterOpponent) {
  SimSetup setup = Presets()[3].setup;
  const RecordedRun without = Simulate(setup);
  EXPECT_GT(Lost(without), without.results.ordinary_edge);
  setup.deferral = 100;
  const RecordedRun with = Simulate(setup);
  EXPECT_LT(Lost(with), with.results.ordinary_edge);
}

TEST(Presets, LostPacketsLeadToADeletion) {
  const RecordedRun recorded = Simulate(Presets()[4].setup);
  ViewedRun run = MakeRun(recorded);
  ASSERT_FALSE(run.history().gaps.empty());
  const TimeNs gap = run.history().gaps.front();
  EXPECT_EQ(run.StateAt(gap).feeds[0].state, FeedState::kGap);
  EXPECT_EQ(run.StateAt(gap).maker, MakerState::kQuoting);
  // It waits 200 us, and the deletion needs 10 us to arrive.
  const ViewState later = run.StateAt(gap + 300 * kMicrosecond);
  EXPECT_EQ(later.maker, MakerState::kBlind);
  for (const auto& sides : later.quotes) {
    for (const ViewState::Quote& quote : sides)
      EXPECT_EQ(quote.state, QuoteState::kEmpty);
  }
  // The snapshots come every 5 ms.
  EXPECT_EQ(run.StateAt(gap + 6 * kMillisecond).feeds[0].state,
            FeedState::kInSync);
}

}  // namespace
}  // namespace strikeline
