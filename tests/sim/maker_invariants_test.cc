#include "sim/maker_invariants.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "apps/scenario.h"
#include "base/time.h"
#include "base/types.h"
#include "journal/journal.h"
#include "journal/records.h"
#include "maker/fit_inputs.h"
#include "maker/path_messages.h"
#include "protocol/order_messages.h"
#include "protocol/wire.h"
#include "sim/faults.h"
#include "sim/invariants.h"
#include "sim/maker_client.h"
#include "sim/sim_client.h"
#include "sim/sim_config.h"
#include "sim/simulator.h"
#include "tests/protocol/packet_builder.h"
#include "world/world_config.h"

namespace strikeline {
namespace {

using ::testing::StartsWith;

// The exchange deletes all quotes about once per second. To come back takes
// five messages, and ten per second are allowed.
TEST(MakerInvariants, RecoveryAllowsForProtection) {
  SimInput input;
  input.config.maker.vol_source = "true";
  input.config.maker.policy = "batch";
  input.config.maker.protection_window = 838 * kMillisecond;
  input.config.maker.protection_volume = 60;
  input.config.world.max_quote_entries = 59;
  input.config.world.throttle_limit = 10;
  input.config.world.move_rate = 40;
  input.config.world.duration = 10 * kSecond;
  input.config.world.seed = 15;
  // At the start, all messages are still available. A lost snapshot does no
  // damage, but the check begins again.
  input.faults.push_back(
      {.start = 2 * kSecond, .type = FaultType::kLostSnapshots, .count = 1});
  MakerClient client(input.config);
  Simulator simulator(input, client);
  simulator.Run();
  EXPECT_EQ(simulator.violation().value_or(Violation{}).what, "");

  const auto journal = JournalReader::Open(simulator.journal());
  int acted = 0;
  for (std::size_t i = 0; journal && i < journal->size(); ++i) {
    if ((*journal)[i].type == RecordType::kProtectionActed) ++acted;
  }
  EXPECT_GE(acted, 10);
}

// Runs without faults, with the settings that a seed draws.
std::string ViolationOf(std::uint64_t seed) {
  SimInput input = ReadScenario(SL_SOURCE_DIR "/scenarios/base.ini", {});
  input.config.world.duration = 20 * kSecond;
  input.config.world.seed = static_cast<std::int64_t>(seed);
  DrawSettings(seed, input.config);
  MakerClient client(input.config);
  Simulator simulator(input, client);
  simulator.Run();
  return simulator.violation().value_or(Violation{}).what;
}

// The market maker leaves with a delta of 1,346. The best price of the future
// has 100 contracts, so the hedge takes 13 orders, of seven messages per
// second.
TEST(MakerInvariants, RecoveryAllowsForHedges) {
  EXPECT_EQ(ViolationOf(1927), "");
}

// The future moves 19 times per second. 14 messages replace all quotes, and 32
// per second are allowed. So the market maker is never done.
TEST(MakerInvariants, RecoveryAllowsForABusyMarket) {
  EXPECT_EQ(ViolationOf(929), "");
}

// The market maker spends nearly all of its 25 messages per second, and still
// has less than three quarters of its quotes for more than two seconds.
TEST(MakerInvariants, RecoveryAllowsForTooManyMoves) {
  for (const std::vector<std::string>& settings :
       {std::vector<std::string>{"world.move_rate=30", "world.sniper_limit=20",
                                 "world.seed=29", "world.duration=30s",
                                 "maker.policy=delete_requote"},
        {"world.move_rate=40", "world.move_size=100", "world.seed=2",
         "world.duration=22s", "maker.policy=worst_first"}}) {
    const SimInput input =
        ReadScenario(SL_SOURCE_DIR "/scenarios/base.ini", settings);
    MakerClient client(input.config);
    Simulator simulator(input, client);
    simulator.Run();
    EXPECT_EQ(simulator.violation().value_or(Violation{}).what, "")
        << settings.back();
  }
}

// With a volatility that is too low or too high, many quotes would trade at
// once, and the exchange refuses them.
TEST(MakerInvariants, RecoveryAllowsForQuotesThatWouldCross) {
  const SimInput input = ReadScenario(
      SL_SOURCE_DIR "/scenarios/default.ini",
      {"maker.vol_source=fixed", "world.quoter_noise=0", "world.duration=8s"});
  MakerClient client(input.config);
  Simulator simulator(input, client);
  simulator.Run();
  EXPECT_EQ(simulator.violation().value_or(Violation{}).what, "");
}

// The market maker knows the volatility, but the others are often wrong. The
// exchange refuses its quotes where they would trade with those of the others.
TEST(MakerInvariants, RecoveryAllowsForWrongPricesOfOthers) {
  const SimInput input =
      ReadScenario(SL_SOURCE_DIR "/scenarios/default.ini",
                   {"maker.vol_source=true", "world.quoter_noise=0.05",
                    "world.seed=1", "world.duration=8s"});
  MakerClient client(input.config);
  Simulator simulator(input, client);
  simulator.Run();
  EXPECT_EQ(simulator.violation().value_or(Violation{}).what, "");
}

// From some time on, it takes the variance for half of what it has found.
class MakerWithWrongPrices : public MakerClient {
 public:
  using MakerClient::MakerClient;
  void OnSurface(TimeNs now, const SurfaceUpdate& update,
                 ClientSink& sink) override {
    SurfaceUpdate changed = update;
    if (now > 4 * kSecond) changed.surface.factor /= 2;
    MakerClient::OnSurface(now, changed, sink);
  }
};

TEST(MakerInvariants, RecoveryNoticesWrongPrices) {
  const SimInput input = ReadScenario(SL_SOURCE_DIR "/scenarios/default.ini",
                                      {"world.duration=12s"});
  MakerWithWrongPrices client(input.config);
  Simulator simulator(input, client);
  simulator.Run();
  EXPECT_EQ(simulator.violation().value_or(Violation{}).invariant, "recovery");
}

TEST(MakerInvariants, RecoveryNoticesWrongPricesInABusyMarket) {
  for (const std::string policy : {"reserve_delete", "delete_requote"}) {
    const SimInput input = ReadScenario(
        SL_SOURCE_DIR "/scenarios/default.ini",
        {"world.duration=12s", "world.move_rate=40", "maker.policy=" + policy});
    MakerWithWrongPrices client(input.config);
    Simulator simulator(input, client);
    simulator.Run();
    EXPECT_EQ(simulator.violation().value_or(Violation{}).invariant, "recovery")
        << policy;
  }
}

// The default settings have a surface for a fourth expiry.
TEST(MakerInvariants, QuotesFourExpiries) {
  const SimInput input = ReadScenario(
      SL_SOURCE_DIR "/scenarios/default.ini",
      {"world.expiry_days=30,90,180,270",
       "world.strike_step=2500,5000,7500,7500", "world.duration=12s"});
  MakerClient client(input.config);
  Simulator simulator(input, client);
  simulator.Run();
  EXPECT_EQ(simulator.violation().value_or(Violation{}).what, "");
}

// The market maker starts again while the connection stalls. So the exchange
// has not noticed yet that the old connection has ended, and the quotes of the
// old process still rest when the new one is about to fit.
TEST(MakerInvariants, FitIgnoresTheOrdersOfAnEarlierProcess) {
  SimInput input = ReadScenario(SL_SOURCE_DIR "/scenarios/default.ini",
                                {"world.duration=5s"});
  input.script.moves = {{.time = 128 * kMillisecond, .value = Price(500'225)}};
  input.faults = {
      {.start = 128 * kMillisecond + 25 * kMicrosecond,
       .type = FaultType::kStall,
       .duration = 50 * kMillisecond},
      {.start = 129 * kMillisecond, .type = FaultType::kClientRestart}};
  MakerClient client(input.config);
  Simulator simulator(input, client);
  simulator.Run();
  EXPECT_EQ(simulator.violation().value_or(Violation{}).what, "");
}

// The connection ends before the market maker knows which orders its last
// quotes have become. The exchange notices only when the stall is over.
TEST(MakerInvariants, FitIgnoresOwnOrdersWhoseAnswerIsLost) {
  SimInput input = ReadScenario(SL_SOURCE_DIR "/scenarios/default.ini",
                                {"world.duration=5s"});
  input.script.moves = {{.time = 128 * kMillisecond, .value = Price(500'225)}};
  const TimeNs start = 128 * kMillisecond + 25 * kMicrosecond;
  // At once, or when these orders have already been in a fit.
  for (const TimeNs cut : {start, start + 20 * kMillisecond}) {
    SCOPED_TRACE(cut);
    input.faults = {{.start = start,
                     .type = FaultType::kStall,
                     .duration = 50 * kMillisecond},
                    {.start = cut, .type = FaultType::kCut, .count = 1}};
    MakerClient client(input.config);
    Simulator simulator(input, client);
    simulator.Run();
    EXPECT_EQ(simulator.violation().value_or(Violation{}).what, "");
  }
}

// Orders settle within 5 ms, and the answers take longer.
TEST(MakerInvariants, FitMayCountOwnOrdersLater) {
  const SimInput input =
      ReadScenario(SL_SOURCE_DIR "/scenarios/default.ini",
                   {"sim.delay_tcp=10ms", "world.duration=10s"});
  MakerClient client(input.config);
  Simulator simulator(input, client);
  simulator.Run();
  EXPECT_EQ(simulator.violation().value_or(Violation{}).what, "");
}

TEST(MakerInvariants, NoticesFitOnOwnOrders) {
  const SimInput input = ReadScenario(SL_SOURCE_DIR "/scenarios/default.ini",
                                      {"world.duration=1s"});
  MakerClient client(input.config);
  Simulator simulator(input, client);
  simulator.Run();
  const FitInputs& inputs = client.fit_path()->inputs();
  ASSERT_FALSE(inputs.used_orders().empty());

  const auto violation_with = [&](std::uint32_t doubtful_fits_later) {
    MakerInvariants invariants(input.config);
    // As if one of these orders were its own.
    invariants.OnRecord(
        MakeRecord(0, Actor::kExchange,
                   QuoteChange{.order_id = inputs.used_orders().front(),
                               .participant = kMaker}));
    invariants.OnRecord(MakeRecord(0, Actor::kFitPath, FitDone{}));
    invariants.CheckFit(0, inputs);
    EXPECT_FALSE(invariants.violation());
    invariants.OnRecord(MakeRecord(
        0, Actor::kFitPath, FitDone{.doubtful_fits = doubtful_fits_later}));
    invariants.CheckFit(10 * kSecond, FitInputs(MakeContracts({}), 1));
    return invariants.violation().value_or(Violation{}).invariant;
  };
  EXPECT_EQ(violation_with(0), "own_orders");
  EXPECT_EQ(violation_with(1), "");
}

TEST(MakerInvariants, NoticesMessagesThatMakeNoSense) {
  const auto error_in = [](const std::vector<std::byte>& message) {
    MakerInvariants invariants{SimConfig{}};
    invariants.OnRequest(0, AsBytes(Logon{.header = HeaderFor<Logon>(1, 0)}));
    invariants.OnRequest(0, message);
    const Violation violation = invariants.violation().value_or(Violation{});
    EXPECT_EQ(violation.invariant, violation.what.empty() ? "" : "message");
    return violation.what;
  };
  const QuoteEntry good{.instrument = 7,
                        .sides = QuoteEntry::kBidBit | QuoteEntry::kAskBit,
                        .bid_price = Price(100),
                        .bid_qty = 1,
                        .ask_price = Price(110),
                        .ask_qty = 1};
  const auto error_with = [&](const std::function<void(QuoteEntry&)>& change) {
    QuoteEntry entry = good;
    change(entry);
    return error_in(MakeMassQuote(2, 0, {{entry}}));
  };
  EXPECT_EQ(error_with([](QuoteEntry&) {}), "");
  EXPECT_EQ(error_with([](QuoteEntry& e) { e.instrument = 0; }),
            "unknown option");
  EXPECT_EQ(error_with([](QuoteEntry& e) { e.instrument = 199; }),
            "unknown option");
  EXPECT_EQ(error_with([](QuoteEntry& e) { e.sides = 0; }),
            "an entry without a side");
  EXPECT_EQ(error_with([](QuoteEntry& e) { e.bid_price = Price(0); }),
            "a bad price for option 7");
  EXPECT_EQ(error_with([](QuoteEntry& e) { e.ask_price = Price(115); }),
            "a bad price for option 7");
  EXPECT_EQ(error_with([](QuoteEntry& e) { e.bid_price = e.ask_price; }),
            "a crossed quote for option 7");
  // Whether a side that is deleted has a price does not matter.
  EXPECT_EQ(error_with([](QuoteEntry& e) {
              e.bid_qty = 0;
              e.bid_price = Price(0);
            }),
            "");

  EXPECT_EQ(error_in(MakeMassQuote(2, 0, {{good, good}})),
            "two entries for one option");
  EXPECT_EQ(error_in(MakeMassQuote(2, 0, {})), "wrong number of entries");
  std::vector<QuoteEntry> entries(
      static_cast<std::size_t>(SimConfig{}.world.max_quote_entries), good);
  for (std::size_t i = 0; i < entries.size(); ++i)
    entries[i].instrument = static_cast<InstrumentId>(i + 1);
  EXPECT_EQ(error_in(MakeMassQuote(2, 0, entries)), "");
  entries.push_back(good);
  EXPECT_EQ(error_in(MakeMassQuote(2, 0, entries)), "wrong number of entries");
  EXPECT_EQ(error_in(MakeMassQuote(3, 0, {{good}})),
            "a message has the number 3, not 2");
  std::vector<std::byte> logon;
  AppendBytes(logon, Logon{.header = HeaderFor<Logon>(2, 0)});
  EXPECT_EQ(error_in(logon), "a connection must begin with its only logon");
  std::vector<std::byte> too_long = MakeMassQuote(2, 0, {{good}});
  too_long.resize(too_long.size() + 8);
  EXPECT_EQ(error_in(too_long), "a message has the wrong length");

  MakerInvariants invariants{SimConfig{}};
  invariants.OnResponse(std::vector<std::byte>(64, std::byte{0xff}));
  EXPECT_EQ(invariants.violation().value_or(Violation{}).what,
            "the exchange sent something else");
}

TEST(MakerInvariants, NoticesRecordsOfErrors) {
  const auto violation_after = [](const auto& body) {
    MakerInvariants invariants{SimConfig{}};
    invariants.OnRecord(MakeRecord(1, Actor::kExchange, body));
    return invariants.violation().value_or(Violation{}).invariant;
  };
  const auto after_reject = [&](RejectReason reason) {
    return violation_after(
        RequestHandled{.participant = kMaker,
                       .reject_reason = static_cast<std::uint8_t>(reason)});
  };
  EXPECT_EQ(after_reject(RejectReason::kBadPrice), "message");
  EXPECT_EQ(after_reject(RejectReason::kThrottled), "limit");
  EXPECT_EQ(after_reject(RejectReason::kQuotesBlocked), "");
  EXPECT_EQ(violation_after(KillSwitch{.reason = 1}), "kill_switch");
  EXPECT_EQ(violation_after(MatchMade{.resting_participant = kMaker,
                                      .incoming_participant = kTakers,
                                      .qty = 101,
                                      .instrument = 1}),
            "max_position");
}

TEST(MakerInvariants, NoticesQuotesThatMustNotRest) {
  // Without trades, a checker that has not seen the run knows the positions.
  const SimInput input = ReadScenario(
      SL_SOURCE_DIR "/scenarios/default.ini",
      {"world.duration=1s", "world.move_rate=0", "world.taker_rate=0"});
  MakerClient client(input.config);
  Simulator simulator(input, client);
  simulator.Run();
  const auto violation_after = [&](MessageType request) {
    MakerInvariants invariants(input.config);
    invariants.OnRecord(MakeRecord(
        0, Actor::kExchange,
        RequestHandled{.participant = kMaker,
                       .message_type = static_cast<std::uint8_t>(request)}));
    invariants.Check(input.config.world.duration, *client.maker(),
                     simulator.world().exchange(), true);
    return invariants.violation().value_or(Violation{}).invariant;
  };
  EXPECT_EQ(violation_after(MessageType::kDeleteAllQuotes), "delete_all");
  EXPECT_EQ(violation_after(MessageType::kMassQuote), "");

  // A market maker that has sent nothing, while an answer is on its way or not
  const MakerClient other(input.config);
  const auto error_with = [&](bool answer_is_on_its_way) {
    MakerInvariants invariants(input.config);
    if (answer_is_on_its_way)
      invariants.OnResponse(AsBytes(Ack{.header = HeaderFor<Ack>(1, 0)}));
    invariants.OnRecord(MakeRecord(0, Actor::kHotPath, RequestSent{}));
    invariants.Check(input.config.world.duration, *other.maker(),
                     simulator.world().exchange(), true);
    return invariants.violation().value_or(Violation{}).what;
  };
  EXPECT_THAT(error_with(true),
              StartsWith("the market maker does not know that"));
  EXPECT_THAT(error_with(false),
              StartsWith("the market maker believes in 0 contracts"));
}

}  // namespace
}  // namespace strikeline
