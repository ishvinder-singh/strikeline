#include "sim/simulator.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include "base/check.h"
#include "base/config.h"
#include "base/time.h"
#include "base/types.h"
#include "book/order_book.h"
#include "feed/feed_handler.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "journal/journal.h"
#include "journal/records.h"
#include "protocol/feed_decoder.h"
#include "protocol/feed_messages.h"
#include "protocol/order_messages.h"
#include "protocol/wire.h"
#include "sim/faults.h"
#include "sim/invariants.h"
#include "sim/sim_client.h"
#include "sim/sim_config.h"
#include "tests/protocol/packet_builder.h"
#include "tests/reference/reference_oracle.h"
#include "tests/seeds.h"
#include "tests/sim/feed_listener.h"
#include "tests/sim/quoting_client.h"
#include "world/script.h"
#include "world/world_config.h"

namespace strikeline {
namespace {

using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::SizeIs;

template <class Body>
struct Timed {
  TimeNs time;
  Body body;
};

// All records of one type in a journal.
template <class Body>
std::vector<Timed<Body>> All(std::span<const std::byte> journal) {
  std::vector<Timed<Body>> found;
  const auto reader = JournalReader::Open(journal);
  if (!reader) return found;
  for (std::size_t i = 0; i < reader->size(); ++i) {
    const Record record = (*reader)[i];
    if (record.type == Body::kType)
      found.push_back({record.time, BodyOf<Body>(record)});
  }
  return found;
}

// The times of all records of a type.
template <class Body>
std::vector<TimeNs> TimesOf(const Simulator& simulator) {
  std::vector<TimeNs> times;
  for (const auto& [time, body] : All<Body>(simulator.journal()))
    times.push_back(time);
  return times;
}

// The setup of a calculated example: three strikes, one expiry, volatility 18%
// everywhere, no jitter, and only scripted moves and trades.
SimInput ExampleInput(const char* moves, const char* trades) {
  SimInput input;
  WorldConfig& world = input.config.world;
  world.expiry_days = {30};
  world.surfaces[0] = {0.18 * 0.18 * 30 / 365, 0, 0, 0, 0.1};
  world.strike_steps = {5'000};
  world.strikes = 3;
  world.surface_sd = 0;
  world.quoters = 1;
  world.quoter_noise = 0;
  world.duration = 310 * kMillisecond;
  input.config.delay_jitter = 0;
  input.config.cost_event = 0;
  input.config.cost_message = 0;
  SL_CHECK(CheckWorldConfig(world).empty());
  SL_CHECK(ReadMoves(moves, input.script).empty());
  SL_CHECK(ReadTrades(trades, world, input.script).empty());
  return input;
}

TEST(Sim, ExchangeProcessesSerially) {
  const SimInput input = ExampleInput(
      "207200400ns, 498525\n",
      "50320us, ordinary, 3, sell, 1\n207200us, sniper, 6, buy, 10\n"
      "207200us, sniper, 1, sell, 10\n");
  FeedListener client(input.config);
  Simulator simulator(input, client);
  simulator.Run();
  EXPECT_THAT(TimesOf<MatchMade>(simulator),
              ElementsAre(50'320'500, 207'200'500, 207'201'000));
  // The move arrived during the first order, after the second one, and costs no
  // time itself.
  EXPECT_THAT(TimesOf<FutureMove>(simulator), ElementsAre(0, 207'201'000));
  EXPECT_THAT(All<SurfaceChange>(simulator.journal()), IsEmpty());
}

// Both lines lose the packet of the second move.
TEST(Sim, HeartbeatShowsALostMoveAndASnapshotRepairsIt) {
  SimInput input = ExampleInput("50300us, 499025\n207200us, 498525\n", "");
  input.config.world.quoters = 0;
  ASSERT_EQ(ReadFaults("207200us, F2, ab, 1", input.faults), "");
  FeedListener client(input.config);
  Simulator simulator(input, client);
  simulator.Run();
  EXPECT_FALSE(simulator.violation());
  const auto of_future = [](const auto& all) {
    std::vector<TimeNs> times;
    for (const auto& [time, event] : all) {
      if (event.channel == Product::kFuture) times.push_back(time);
    }
    return times;
  };
  // A heartbeat follows 1 ms after the last packet, snapshots come every 5 ms,
  // and both take 10 us.
  EXPECT_THAT(of_future(All<GapOpened>(simulator.journal())),
              ElementsAre(208'210'000));
  const auto installed = of_future(All<SnapshotInstalled>(simulator.journal()));
  EXPECT_EQ(installed.back(), 210'010'000);
  EXPECT_THAT(of_future(All<GapClosed>(simulator.journal())),
              ElementsAre(210'010'000));
  EXPECT_EQ(client.feed(Product::kFuture).next_seq(), 4u);
}

TEST(Sim, FaultsCanHitTheFirstPacket) {
  SimInput input = ExampleInput("", "");
  input.config.world.duration = kMillisecond / 2;
  ASSERT_EQ(ReadFaults("0us, F2, ab, 1", input.faults), "");
  FeedListener client(input.config);
  Simulator simulator(input, client);
  simulator.Run();
  EXPECT_EQ(client.feed(Product::kFuture).state(), FeedState::kWaiting);
}

// A small market in which much happens.
SimInput BusyInput(std::uint64_t seed, const char* profile) {
  SimInput input;
  SimConfig& config = input.config;
  WorldConfig& world = config.world;
  world.seed = static_cast<std::int64_t>(seed);
  world.expiry_days = {30, 90};
  world.strike_steps = {2'500, 5'000};
  world.strikes = 3;
  world.move_rate = 200;
  world.taker_rate = 300;
  world.snipers = 2;
  world.sniper_limit = 20;
  world.throttle_limit = 30;
  world.throttle_window = 100 * kMillisecond;
  world.reject_limit = 40;
  world.max_quote_entries = 8;
  world.snapshot_interval_options = 20 * kMillisecond;
  world.duration = 2 * kSecond;
  if (seed % 2 == 0) world.deferral = 200 * kMicrosecond;
  if (seed % 3 == 0) config.delay_jitter = 20 * kMicrosecond;
  config.cost_event = 0;
  config.cost_message = 0;
  config.profile = profile;
  input.faults = DrawFaults(profile, seed, world.duration);
  input.commit = "0123456789012345678901234567890123456789";
  return input;
}

struct Finished {
  std::unique_ptr<QuotingClient> client;
  std::unique_ptr<Simulator> simulator;
};

Finished RunBusy(const SimInput& input, BookOracle* oracle = nullptr) {
  auto client = std::make_unique<QuotingClient>(input.config);
  auto simulator = std::make_unique<Simulator>(input, *client, oracle);
  simulator->Run();
  return {std::move(client), std::move(simulator)};
}

TEST(Sim, SameSeedSameJournal) {
  const SimInput input = BusyInput(7, "hostile");
  const Finished first = RunBusy(input);
  const Finished second = RunBusy(input);
  EXPECT_TRUE(std::ranges::equal(first.simulator->journal(),
                                 second.simulator->journal()));
  EXPECT_NE(HashJournal(RunBusy(BusyInput(8, "hostile")).simulator->journal()),
            HashJournal(first.simulator->journal()));
  // The same on every platform. It changes with every change of the behaviour
  // or of the journal's format.
  EXPECT_EQ(HashJournal(first.simulator->journal()), 9436528418995727544u);
}

TEST(Journal, ContainsFullConfig) {
  const SimInput input = BusyInput(4, "lossy");
  const Finished run = RunBusy(input);
  const auto reader = JournalReader::Open(run.simulator->journal());
  if (!reader) FAIL();
  EXPECT_EQ(reader->header().seed, 4u);
  const std::string text(reader->config());
  // Values that differ from the defaults and values that do not.
  EXPECT_THAT(text, HasSubstr("\nmove_rate = 200\n"));
  EXPECT_THAT(text, HasSubstr("\nsurface_half_life = 30000000000ns\n"));
  EXPECT_THAT(text, HasSubstr("\nprofile = lossy\n"));
  EXPECT_THAT(text, HasSubstr("# fault: " + Describe(input.faults[0]) + "\n"));

  // The text alone repeats the run.
  SimInput again;
  Config config;
  AddSimKeys(config, again.config);
  ASSERT_EQ(config.Read(text), "");
  again.faults = DrawFaults(again.config.profile,
                            static_cast<std::uint64_t>(again.config.world.seed),
                            again.config.world.duration);
  EXPECT_EQ(HashJournal(RunBusy(again).simulator->journal()),
            HashJournal(run.simulator->journal()));
}

TEST(Journal, NamesScriptedMovesAndTrades) {
  const SimInput input =
      ExampleInput("50300us, 499025\n", "50320us, sniper, 3, sell, 1\n");
  EXPECT_THAT(DescribeInput(input),
              HasSubstr("# moves: 1\n# move: 50300000ns, 499025\n"
                        "# trades: 1\n"
                        "# trade: 50320000ns, sniper, 3, sell, 1\n"));
  // An empty list means that nothing moves. Without one, the world draws.
  EXPECT_THAT(DescribeInput(ExampleInput("", "")),
              HasSubstr("# moves: 0\n# trades: 0\n"));
  EXPECT_THAT(DescribeInput(SimInput{}), testing::Not(HasSubstr("# moves")));
}

// What has happened over many runs, so that no check passes because nothing
// happened.
struct Coverage {
  std::map<FaultType, int> faults;
  std::map<std::string, std::uint64_t> counts;
};

void Count(const Finished& run, const SimInput& input, Coverage& coverage) {
  for (const Fault& fault : input.faults) ++coverage.faults[fault.type];
  auto& counts = coverage.counts;
  const std::span<const std::byte> journal = run.simulator->journal();
  counts["matches"] += All<MatchMade>(journal).size();
  counts["protection"] += All<ProtectionActed>(journal).size();
  counts["silence"] += All<SilenceStarted>(journal).size();
  counts["audits"] += All<Audit>(journal).size();
  counts["epochs"] += All<EpochStarted>(journal).size() - 1;
  std::set<TimeNs> installed;
  for (const auto& [time, event] : All<SnapshotInstalled>(journal))
    installed.insert(time);
  for (const auto& [time, event] : All<GapClosed>(journal)) {
    ++counts[installed.contains(time) ? "gaps closed by a snapshot"
                                      : "gaps closed by a line"];
  }
  for (const auto& [time, request] : All<RequestHandled>(journal)) {
    if (request.reject_reason == 3) {
      ++counts[request.participant == kMaker ? "maker over the limit"
                                             : "sniper over the limit"];
    }
  }
  counts["digests"] += run.simulator->invariants().digests_checked();
  counts["connections"] +=
      static_cast<std::uint64_t>(run.client->connections());
  counts["cut messages"] +=
      static_cast<std::uint64_t>(run.client->cut_messages());
  // A fault without a duration has done its work within a second. The longest
  // is the loss of 20 snapshot packets of the options.
  const bool had_time_to_recover =
      std::ranges::all_of(input.faults, [&](const Fault& fault) {
        return fault.start + fault.duration + kSecond <=
               input.config.world.duration;
      });
  if (had_time_to_recover) ++counts["runs with time to recover"];
  for (const Product channel : {Product::kFuture, Product::kOptions}) {
    const FeedHandler& feed = run.client->feed(channel);
    EXPECT_EQ(feed.failed_audits(), 0u);
    EXPECT_EQ(feed.book_errors(), 0u);
    if (had_time_to_recover) {
      EXPECT_EQ(feed.state(), FeedState::kInSync);
    }
  }
}

void RunSeeds(const char* profile, std::uint64_t seeds, Coverage& coverage) {
  ForEachSeed(seeds, [&](std::uint64_t seed) {
    const SimInput input = BusyInput(seed, profile);
    ReferenceOracle oracle(MakeExchangeConfig(input.config.world));
    const Finished run = RunBusy(input, &oracle);
    const auto& violation = run.simulator->violation();
    EXPECT_FALSE(violation) << violation->invariant << " at " << violation->time
                            << ": " << violation->what;
    EXPECT_GT(oracle.comparisons(), 5u);
    Count(run, input, coverage);
  });
}

TEST(Sim, HoldsItsInvariantsInCalmRuns) {
  Coverage coverage;
  RunSeeds("calm", 20, coverage);
  EXPECT_EQ(coverage.counts["gaps closed by a line"], 0u);
  EXPECT_EQ(coverage.counts["gaps closed by a snapshot"], 0u);
  EXPECT_EQ(coverage.counts["silence"], 0u);
}

TEST(Sim, HoldsItsInvariantsInLossyRuns) {
  Coverage coverage;
  RunSeeds("lossy", 40, coverage);
  if (FixedSeed() != 0) return;
  EXPECT_EQ(coverage.faults.size(), 6u);
  EXPECT_GE(coverage.counts["gaps closed by a line"], 5u);
  EXPECT_GE(coverage.counts["gaps closed by a snapshot"], 5u);
}

TEST(Sim, HoldsItsInvariantsInHostileRuns) {
  Coverage coverage;
  RunSeeds("hostile", 80, coverage);
  if (FixedSeed() != 0) return;
  EXPECT_EQ(coverage.faults.size(), 12u);
  for (const char* const name :
       {"matches", "protection", "silence", "audits", "epochs",
        "gaps closed by a line", "gaps closed by a snapshot",
        "maker over the limit", "sniper over the limit", "digests",
        "cut messages", "runs with time to recover"}) {
    EXPECT_GE(coverage.counts[name], 5u) << name;
  }
  EXPECT_GT(coverage.counts["connections"], 160u);
}

// Sends given messages at given times, and writes down what happens to it.
class ScriptedClient final : public SimClient {
 public:
  struct Step {
    TimeNs time;
    std::vector<std::byte> message;  // empty: closes the connection
  };
  explicit ScriptedClient(std::vector<Step> steps) : steps_(std::move(steps)) {}

  [[nodiscard]] const std::vector<std::string>& log() const { return log_; }

  void OnFeedPacket(TimeNs /*now*/, Product /*channel*/, FeedStream /*stream*/,
                    std::span<const std::byte> /*packet*/,
                    ClientSink& /*sink*/) override {}
  void OnTimer(TimeNs /*now*/, ClientSink& sink) override {
    const Step& step = steps_[next_++];
    if (step.message.empty()) {
      sink.CloseConnection();
    } else {
      sink.Send(step.message);
    }
  }
  [[nodiscard]] TimeNs NextTimer() const override {
    return next_ < steps_.size() ? steps_[next_].time : kNever;
  }
  [[nodiscard]] bool wants_connection() const override { return true; }
  void OnConnected(TimeNs now, ClientSink& /*sink*/) override {
    Log(now, "connected");
  }
  void OnOrderBytes(TimeNs now, std::span<const std::byte> bytes,
                    ClientSink& /*sink*/) override {
    Log(now, std::to_string(bytes.size()) + " bytes");
  }
  void OnDisconnected(TimeNs now, ClientSink& /*sink*/) override {
    Log(now, "disconnected");
  }
  void OnRestart(TimeNs now) override { Log(now, "restarted"); }
  [[nodiscard]] std::optional<Belief> BeliefAbout(
      Product /*channel*/) const override {
    return std::nullopt;
  }

 private:
  void Log(TimeNs now, const std::string& what) {
    log_.push_back(std::to_string(now) + " " + what);
  }

  std::vector<Step> steps_;
  std::size_t next_ = 0;
  std::vector<std::string> log_;
};

template <class Message>
std::vector<std::byte> Bytes(std::uint32_t seq, Message message) {
  message.header = HeaderFor<Message>(seq, 0);
  std::vector<std::byte> bytes;
  AppendBytes(bytes, message);
  return bytes;
}

std::vector<std::byte> LogonBytes() {
  return Bytes(1, Logon{.participant = kMaker});
}

SimInput ConnectionInput(const char* faults) {
  SimInput input = ExampleInput("", "");
  input.config.world.duration = 150 * kMillisecond;
  SL_CHECK(ReadFaults(faults, input.faults).empty());
  return input;
}

TEST(Sim, RequestsAndDeferredOrdersTakeTheExchangesTime) {
  SimInput input = ConnectionInput("");
  input.config.world.deferral = 20 * kMicrosecond;
  // A buy at a price that reaches the quote of the quoter.
  ScriptedClient client(
      {{.time = kMillisecond, .message = LogonBytes()},
       {.time = 30 * kMillisecond, .message = Bytes(2, DeleteAllQuotes{})},
       {.time = 30 * kMillisecond,
        .message =
            Bytes(3, NewOrder{.client_order_id = 1,
                              .price = Price(20'000),
                              .qty = 1,
                              .instrument = 1,
                              .side = Side::kBid,
                              .tif = TimeInForce::kImmediateOrCancel})}});
  Simulator simulator(input, client);
  simulator.Run();
  EXPECT_THAT(TimesOf<ConnectionChange>(simulator), ElementsAre(1'010'500));
  EXPECT_THAT(TimesOf<RequestHandled>(simulator),
              ElementsAre(30'010'500, 30'011'000));
  EXPECT_THAT(TimesOf<MatchMade>(simulator), ElementsAre(30'031'500));
  // The answers need 10 us. The last one has an acknowledgement and a fill.
  EXPECT_THAT(client.log(),
              ElementsAre(HasSubstr("0 connected"), HasSubstr("1020500 "),
                          HasSubstr("30020500 "), HasSubstr("30021000 "),
                          HasSubstr("30041500 ")));
}

TEST(Sim, CutsAConnectionAfterAByte) {
  const std::string logon_size = std::to_string(sizeof(Logon));
  const std::vector<ScriptedClient::Step> steps = {
      {.time = kMillisecond, .message = LogonBytes()},
      {.time = 2 * kMillisecond, .message = Bytes(2, DeleteAllQuotes{})}};
  {
    // Within the logon: the exchange never sees it.
    ScriptedClient client(steps);
    Simulator simulator(ConnectionInput("0us, F9, -, 20"), client);
    simulator.Run();
    EXPECT_THAT(TimesOf<ConnectionChange>(simulator), IsEmpty());
    EXPECT_THAT(client.log(), ElementsAre("0 connected", "1010000 disconnected",
                                          "101010000 connected"));
  }
  {
    // After its last byte: only the answer is lost.
    ScriptedClient client(steps);
    Simulator simulator(ConnectionInput(("0us, F9, -, " + logon_size).c_str()),
                        client);
    simulator.Run();
    // The logon, and the end, which arrives while the exchange is busy with it.
    EXPECT_THAT(TimesOf<ConnectionChange>(simulator),
                ElementsAre(1'010'500, 1'010'500));
    EXPECT_THAT(client.log(), ElementsAre("0 connected", "1010000 disconnected",
                                          "101010000 connected"));
  }
  {
    // Within the answer.
    const std::string after = std::to_string(sizeof(Logon) + 5);
    ScriptedClient client(steps);
    Simulator simulator(ConnectionInput(("0us, F9, -, " + after).c_str()),
                        client);
    simulator.Run();
    EXPECT_THAT(client.log(),
                ElementsAre("0 connected", "1020500 5 bytes",
                            "1020500 disconnected", "101020500 connected"));
  }
}

TEST(Sim, EachEndLearnsThatTheOtherHasClosed) {
  ScriptedClient client({{.time = kMillisecond, .message = LogonBytes()},
                         {.time = 2 * kMillisecond, .message = {}}});
  Simulator simulator(ConnectionInput(""), client);
  simulator.Run();
  EXPECT_THAT(TimesOf<ConnectionChange>(simulator),
              ElementsAre(1'010'500, 2'010'000));
  EXPECT_EQ(client.log().back(), "102000000 connected");

  // The exchange restarts.
  ScriptedClient other({{.time = kMillisecond, .message = LogonBytes()}});
  Simulator restart(ConnectionInput("40ms, F12, -, -"), other);
  restart.Run();
  ASSERT_THAT(other.log(), SizeIs(4));
  EXPECT_EQ(other.log()[2], "40010000 disconnected");
  EXPECT_EQ(other.log()[3], "140010000 connected");
}

// Its first message leaves 2 us after the event, the others 1 us apart. What
// arrives meanwhile waits.
TEST(Sim, ClientNeedsTimeForItsWork) {
  SimInput input = ConnectionInput("");
  input.config.cost_event = 1'500;
  input.config.cost_message = 500;
  ScriptedClient client(
      {{.time = kMillisecond, .message = LogonBytes()},
       {.time = 2 * kMillisecond, .message = Bytes(2, DeleteAllQuotes{})},
       {.time = 2 * kMillisecond, .message = Bytes(3, DeleteAllQuotes{})},
       {.time = 2 * kMillisecond, .message = {}}});
  Simulator simulator(input, client);
  simulator.Run();
  // 10 us on the way, 0.5 us at the exchange.
  EXPECT_THAT(TimesOf<RequestHandled>(simulator),
              ElementsAre(2'012'500, 2'014'500));
  // The connection ends 1.5 us after the last event began.
  EXPECT_THAT(TimesOf<ConnectionChange>(simulator),
              ElementsAre(1'012'500, 2'015'500));
}

TEST(Sim, ClientPausesAndRestarts) {
  {
    ScriptedClient client(
        {{.time = kMillisecond, .message = LogonBytes()},
         {.time = 2 * kMillisecond, .message = Bytes(2, DeleteAllQuotes{})}});
    Simulator simulator(ConnectionInput("1005us, F10, -, 5ms"), client);
    simulator.Run();
    // The answer to the logon waits, and so does the timer.
    EXPECT_THAT(client.log(), ElementsAre("0 connected", HasSubstr("6005000 "),
                                          HasSubstr("6025500 ")));
  }
  ScriptedClient client(
      {{.time = kMillisecond, .message = LogonBytes()},
       {.time = 120 * kMillisecond, .message = LogonBytes()}});
  Simulator simulator(ConnectionInput("10ms, F11, -, -"), client);
  simulator.Run();
  EXPECT_THAT(
      client.log(),
      ElementsAre("0 connected", HasSubstr("1020500 "), "10000000 restarted",
                  "110000000 connected", HasSubstr("120020500 ")));
  // The exchange learns that the old connection has ended.
  EXPECT_THAT(TimesOf<ConnectionChange>(simulator),
              ElementsAre(1'010'500, 10'010'000, 120'010'500));
}

// A client without books never recovers. It gets 3 s, and some more for the
// delays, after the last harm.
TEST(Sim, DemandsRecoveryAfterTheLastHarm) {
  const auto violated = [](TimeNs duration, const char* faults,
                           const char* moves = "") {
    SimInput input = ExampleInput(moves, "");
    input.config.world.duration = duration;
    SL_CHECK(ReadFaults(faults, input.faults).empty());
    ScriptedClient client({});
    Simulator simulator(input, client);
    simulator.Run();
    return simulator.violation().value_or(Violation{}).invariant;
  };
  // Of line B, and two snapshot intervals.
  constexpr TimeNs kDelays = 12 * kMicrosecond + 100 * kMillisecond;
  EXPECT_EQ(violated(3 * kSecond + kDelays, ""), "recovery");
  EXPECT_EQ(violated(3 * kSecond + kDelays - 1, ""), "");
  // The exchange restarts 0.9 s and 0.8 s after the start.
  EXPECT_EQ(violated(4 * kSecond, "900ms, F12, -, -"), "");
  EXPECT_EQ(violated(4 * kSecond, "800ms, F12, -, -"), "recovery");
  // Both lines are dead for 300 ms.
  EXPECT_EQ(violated(4 * kSecond, "700ms, F6, ab, 300ms"), "");
  EXPECT_EQ(violated(4 * kSecond, "500ms, F6, ab, 300ms"), "recovery");
  // The loss waits for a move, or never happens.
  EXPECT_EQ(violated(4 * kSecond, "100ms, F1, a, 1", "950ms, 499025"), "");
  EXPECT_EQ(violated(4 * kSecond, "100ms, F1, a, 1", "850ms, 499025"),
            "recovery");
  EXPECT_EQ(violated(4 * kSecond, "950ms, F1, a, 1"), "recovery");
}

// If one line lags far behind, the other's packets can fill a handler's buffer
// again and again. Two lines that are equally slow do no harm.
TEST(Sim, DemandsNoRecoveryIfOneLineLagsFarBehind) {
  const auto violated = [](TimeNs line_a, TimeNs line_b, TimeNs jitter) {
    SimInput input = ExampleInput("", "");
    input.config.world.duration = 10 * kSecond;
    input.config.delay_line_a = line_a;
    input.config.delay_line_b = line_b;
    input.config.delay_jitter = jitter;
    ScriptedClient client({});
    Simulator simulator(input, client);
    simulator.Run();
    return simulator.violation().value_or(Violation{}).invariant;
  };
  EXPECT_EQ(violated(kSecond, kSecond, 0), "recovery");
  EXPECT_EQ(violated(kMillisecond, 0, 0), "recovery");
  EXPECT_EQ(violated(kMillisecond + 1, 0, 0), "");
  EXPECT_EQ(violated(0, kSecond, 0), "");
  EXPECT_EQ(violated(0, 0, 51 * kMicrosecond), "");
}

// A restart waits until the exchange has done the work that came before.
TEST(Sim, CountsRecoveryFromTheRestartItself) {
  std::string trades;
  for (int i = 0; i < 1'000; ++i) trades += "0ns, ordinary, 0, buy, 1\n";
  SimInput input = ExampleInput("", trades.c_str());
  input.config.world.exchange_cost = kMillisecond;
  input.config.world.duration = 4 * kSecond + 50 * kMillisecond;
  ASSERT_EQ(ReadFaults("100ms, F12, -, -", input.faults), "");
  ScriptedClient client({});
  Simulator simulator(input, client);
  simulator.Run();
  EXPECT_THAT(TimesOf<EpochStarted>(simulator), ElementsAre(0, kSecond));
  EXPECT_FALSE(simulator.violation());
}

// A loss waits for a packet that changes the book. In a quiet market that can
// be long after the fault's start, and the time to recover begins there.
TEST(Sim, AllowsTimeToRecoverFromALateLoss) {
  SimInput input = ExampleInput("9s, 499025\n", "");
  input.config.world.duration = 10 * kSecond;
  input.config.world.snapshot_interval_future = 2 * kSecond;
  input.config.world.snapshot_interval_options = 2 * kSecond;
  ASSERT_EQ(ReadFaults("1s, F2, ab, 1", input.faults), "");
  FeedListener client(input.config);
  Simulator simulator(input, client);
  simulator.Run();
  EXPECT_EQ(client.feed(Product::kFuture).state(), FeedState::kGap);
  EXPECT_EQ(simulator.violation().value_or(Violation{}).what, "");
}

// Believes that a packet with a higher number is the next one.
class NaiveClient final : public SimClient {
 public:
  void OnFeedPacket(TimeNs /*now*/, Product channel, FeedStream /*stream*/,
                    std::span<const std::byte> packet,
                    ClientSink& /*sink*/) override {
    const auto header = Load<PacketHeader>(packet);
    if (channel != Product::kFuture || header.seq <= last_seq_ ||
        header.kind != PacketKind::kIncremental) {
      return;
    }
    last_seq_ = header.seq;
    ForEachMessage(packet, [this]<class Message>(const Message& message) {
      if constexpr (std::is_same_v<Message, OrderAdd>) {
        static_cast<void>(book_.Add(ToOrder(message)));
      } else if constexpr (std::is_same_v<Message, OrderDelete>) {
        static_cast<void>(book_.Delete(message.order_id));
      } else if constexpr (std::is_same_v<Message, OrderExecute>) {
        static_cast<void>(book_.Execute(message.order_id, message.qty));
      }
    });
  }
  void OnTimer(TimeNs /*now*/, ClientSink& /*sink*/) override {}
  [[nodiscard]] TimeNs NextTimer() const override { return kNever; }
  void OnRestart(TimeNs /*now*/) override {}
  [[nodiscard]] std::optional<Belief> BeliefAbout(
      Product channel) const override {
    if (channel != Product::kFuture) return std::nullopt;
    return Belief{.last_packet = {.epoch = 1, .seq = last_seq_},
                  .book = &book_};
  }

 private:
  static Order ToOrder(const OrderAdd& message) {
    return {.id = message.order_id,
            .instrument = message.instrument,
            .side = message.side,
            .price = message.price,
            .qty = message.qty};
  }

  std::uint64_t last_seq_ = 0;
  OrderBook book_{kFutureId, 1, 1'000};
};

TEST(Sim, ShrinksAPlantedBug) {
  SimInput input = BusyInput(1, "calm");
  // Line A is dead when line B loses a packet, and the next heartbeat shows it.
  // Each alone does no harm, and the others are noise.
  ASSERT_EQ(ReadFaults("100ms, F7, -, 5\n200ms, F1, a, 1\n300ms, F5, a, 400ms\n"
                       "350ms, F4, b, 2\n400ms, F8, -, 20ms\n500ms, F1, b, 1\n"
                       "900ms, F3, b, 50\n950ms, F7, -, 20\n",
                       input.faults),
            "");
  const auto fails = [&input](const std::vector<Fault>& faults) {
    SimInput run = input;
    run.faults = faults;
    NaiveClient client;
    Simulator simulator(run, client);
    simulator.Run();
    return simulator.violation() &&
           simulator.violation()->invariant == "client_sync";
  };
  ASSERT_TRUE(fails(input.faults));
  const std::vector<Fault> left = ShrinkFaults(input.faults, fails);
  std::vector<std::string> lines;
  lines.reserve(left.size());
  for (const Fault& fault : left) lines.push_back(Describe(fault));
  EXPECT_THAT(lines, ElementsAre("300000000ns, F5, a, 400000000ns",
                                 "500000000ns, F1, b, 1"));
}

}  // namespace
}  // namespace strikeline
