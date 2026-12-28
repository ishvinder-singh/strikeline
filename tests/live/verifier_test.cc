#include "live/verifier.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iterator>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <vector>

#include "apps/scenario.h"
#include "base/time.h"
#include "base/types.h"
#include "journal/journal.h"
#include "journal/records.h"
#include "live/wire_log.h"
#include "protocol/order_messages.h"
#include "sim/faults.h"
#include "sim/sim_config.h"
#include "sim/simulator.h"
#include "tests/live/logging_client.h"
#include "world/world_config.h"

namespace strikeline {
namespace {

using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;
using ::testing::StartsWith;

// Its journal holds the records of both programs, so it serves as that of
// either.
struct RecordedRun {
  SimConfig config;
  std::vector<std::byte> log;
  std::vector<std::byte> fit_log;
  std::vector<Record> records;
};

// With lost packets.
RecordedRun Simulate() {
  SimInput input = ReadScenario(SL_SOURCE_DIR "/scenarios/stress.ini", {});
  input.config.world.duration = 5 * kSecond;
  input.faults = DrawFaults("lossy", 4, input.config.world.duration);
  LoggingClient client(input.config);
  Simulator simulator(input, client);
  simulator.Run();
  EXPECT_FALSE(simulator.violation());
  EXPECT_EQ(client.hot_logs().size(), 1u);
  RecordedRun run{.config = input.config,
                  .log = client.hot_logs().front(),
                  .fit_log = client.fit_logs().front(),
                  .records = {}};
  const auto journal = JournalReader::Open(simulator.journal());
  if (!journal) return run;
  for (std::size_t i = 0; i < journal->size(); ++i)
    run.records.push_back((*journal)[i]);
  return run;
}

// `change` gets each record and returns whether it stays.
Verifier Verify(const RecordedRun& run,
                const std::function<bool(Record&)>& change) {
  std::vector<std::byte> bytes =
      MakeFileStart(JournalHeader::kMagic, Program::kSim, 0, "", "");
  for (Record record : run.records) {
    if (!change(record)) continue;
    const auto more = std::as_bytes(std::span(&record, 1));
    bytes.insert(bytes.end(), more.begin(), more.end());
  }
  Verifier verifier(run.config.world, run.config.maker.max_position);
  if (const auto journal = JournalReader::Open(bytes)) {
    verifier.AddWorldJournal(*journal);
    verifier.AddMakerJournal(*journal);
  }
  verifier.AddWireLog(run.log);
  verifier.AddFitLog(run.fit_log);
  verifier.Finish();
  return verifier;
}

// Like MakeRecord, but keeps the number.
template <class Body>
void Replace(Record& record, const Body& body) {
  const std::uint32_t number = record.number;
  record = MakeRecord(record.time, record.actor, body);
  record.number = number;
}

// Changes the 20th record for which `change` returns true.
template <class Body>
std::vector<std::string> ErrorsAfter(const RecordedRun& run,
                                     const std::function<bool(Body&)>& change) {
  int seen = 0;
  return Verify(run,
                [&](Record& record) {
                  if (record.type != Body::kType) return true;
                  Body body = BodyOf<Body>(record);
                  if (change(body) && ++seen == 20) Replace(record, body);
                  return true;
                })
      .errors();
}

TEST(Verifier, FindsNothingInAGoodRun) {
  const RecordedRun run = Simulate();
  const Verifier verifier = Verify(run, [](Record&) { return true; });
  EXPECT_THAT(verifier.errors(), IsEmpty());
  const Verifier::Counts& counts = verifier.counts();
  EXPECT_GT(counts.trades, 20);
  EXPECT_GT(counts.hedges, 20);
  EXPECT_GT(counts.mass_quotes, 20);
  EXPECT_GT(counts.audits, 20);
  EXPECT_GT(counts.packets, 1'000);
  EXPECT_EQ(counts.logons, 1);
  EXPECT_EQ(counts.epochs, 1);
  EXPECT_GT(counts.accepted_fits, 20);
  EXPECT_EQ(counts.doubtful_fits, 0);
  std::set<OrderId> quotes;
  for (const Record& record : run.records) {
    if (record.type != RecordType::kQuoteChange) continue;
    if (const OrderId id = BodyOf<QuoteChange>(record).order_id; id != 0)
      quotes.insert(id);
  }
  EXPECT_EQ(counts.own_orders, std::ssize(quotes));
}

// The exchange answers them for free.
TEST(Verifier, DoesNotCountHeartbeatsAsMessages) {
  int heartbeats = 0;
  const Verifier verifier = Verify(Simulate(), [&](Record& record) {
    if (record.type != RecordType::kPolicyRun) return true;
    ++heartbeats;
    Replace(record, RequestHandled{.participant = kMaker,
                                   .message_type = static_cast<std::uint8_t>(
                                       MessageType::kHeartbeat)});
    return true;
  });
  EXPECT_GT(heartbeats, 1'000);
  EXPECT_THAT(verifier.errors(), IsEmpty());
}

// The journal of a killed world lacks its last records.
TEST(Verifier, AcceptsOwnOrdersAfterTheEndOfTheJournal) {
  const Verifier verifier = Verify(Simulate(), [](Record& record) {
    return record.type != RecordType::kQuoteChange || record.time < 4 * kSecond;
  });
  EXPECT_THAT(verifier.errors(), Not(Contains(StartsWith("own_orders"))));
}

// The receiver, the hot path's log and the filter in the kernel each count the
// packets of the future's feed.
TEST(Verifier, ComparesTheCountsOfTheFeed) {
  RecordedRun run = Simulate();
  std::uint64_t packets = 0;
  WireLogReader log(run.log);
  while (const auto entry = log.Next())
    if (entry->header.kind == WireKind::kFeedPacket) ++packets;
  ASSERT_GT(packets, 1'000u);

  const auto errors_with = [&](const FeedReceived& feed) {
    Record last = run.records.back();
    for (const Record& record : run.records)
      if (record.actor == Actor::kHotPath) last = record;
    RecordedRun complete = run;
    complete.records.push_back(MakeRecord(last.time, Actor::kHotPath, feed));
    complete.records.back().number = last.number + 1;
    return Verify(complete, [](Record&) { return true; }).errors();
  };
  const FeedReceived good{
      .receiver = static_cast<std::uint64_t>(ReceiverKind::kAfXdpCopy),
      .seen = packets + 10,
      .received = packets,
      .rejected = 1,
      .unread = 2,
      .dropped = 7};
  EXPECT_THAT(errors_with(good), IsEmpty());
  FeedReceived lost = good;
  ++lost.seen;
  EXPECT_THAT(errors_with(lost), Contains(StartsWith("feed")));
  FeedReceived not_logged = good;
  ++not_logged.seen;
  ++not_logged.received;
  EXPECT_THAT(errors_with(not_logged), Contains(StartsWith("feed")));

  // Without a filter, nobody has seen anything.
  EXPECT_THAT(errors_with({.received = packets}), IsEmpty());
  EXPECT_THAT(errors_with({.received = packets - 1}),
              Contains(StartsWith("feed")));
}

TEST(Verifier, NoticesEveryKindOfError) {
  const RecordedRun run = Simulate();
  // A record is missing.
  int records = 0;
  EXPECT_THAT(Verify(run, [&](Record&) { return ++records != 500; }).errors(),
              Contains(StartsWith("complete")));
  EXPECT_THAT(Verify(run,
                     [&](Record& record) {
                       if (record.number == 500) record.actor = Actor{0};
                       return true;
                     })
                  .errors(),
              Contains(HasSubstr("a record of nobody")));
  for (const Losses& losses :
       {Losses{.records = 1}, Losses{.wire_log_entries = 1},
        Losses{.packets_not_sent = 1}}) {
    EXPECT_THAT(Verify(run,
                       [&](Record& record) {
                         if (record.type == RecordType::kEpochStarted)
                           Replace(record, losses);
                         return true;
                       })
                    .errors(),
                Contains(HasSubstr("reports losses")));
  }

  EXPECT_THAT(ErrorsAfter<Audit>(run,
                                 [](Audit& audit) {
                                   ++audit.digest;
                                   return true;
                                 }),
              Contains(StartsWith("audits")));
  EXPECT_THAT(ErrorsAfter<ResponseReceived>(
                  run,
                  [](ResponseReceived& response) {
                    ++response.position;
                    return MessageType{response.message_type} ==
                           MessageType::kFill;
                  }),
              Contains(StartsWith("fills")));
  // The market maker has not heard of the last fill.
  const auto is_fill = [](const Record& record) {
    return record.type == RecordType::kResponseReceived &&
           MessageType{BodyOf<ResponseReceived>(record).message_type} ==
               MessageType::kFill;
  };
  auto fills_left = std::ranges::count_if(run.records, is_fill);
  EXPECT_THAT(Verify(run,
                     [&](Record& record) {
                       if (is_fill(record) && --fills_left == 0)
                         Replace(record, ResponseReceived{});
                       return true;
                     })
                  .errors(),
              ElementsAre(HasSubstr("the market maker has heard of")));
  EXPECT_THAT(ErrorsAfter<MatchMade>(run,
                                     [](MatchMade& match) {
                                       match.qty += 1'000;
                                       return match.instrument != kFutureId &&
                                              match.resting_participant ==
                                                  kMaker;
                                     }),
              Contains(StartsWith("max_position")));
  EXPECT_THAT(ErrorsAfter<QuoteChange>(run,
                                       [](QuoteChange& change) {
                                         change.order_id += 1'000'000;
                                         return change.order_id > 1'000'100;
                                       }),
              Contains(StartsWith("own_orders")));
  EXPECT_THAT(ErrorsAfter<QuoteSent>(run,
                                     [](QuoteSent& quote) {
                                       quote.ask_price = quote.bid_price;
                                       return quote.bid_qty > 0 &&
                                              quote.ask_qty > 0;
                                     }),
              Contains(StartsWith("message")));
  for (const auto price : {&QuoteSent::bid_price, &QuoteSent::ask_price}) {
    EXPECT_THAT(ErrorsAfter<QuoteSent>(
                    run,
                    [&](QuoteSent& quote) {
                      quote.*price = Price((quote.*price).units() + 1);
                      return quote.bid_qty > 0 && quote.ask_qty > 0;
                    }),
                Contains(StartsWith("message")));
  }
  EXPECT_THAT(ErrorsAfter<RequestHandled>(
                  run,
                  [](RequestHandled& request) {
                    request.reject_reason =
                        static_cast<std::uint8_t>(RejectReason::kBadPrice);
                    return request.participant == kMaker;
                  }),
              Contains(StartsWith("message")));
  EXPECT_THAT(ErrorsAfter<RequestHandled>(run,
                                          [](RequestHandled& request) {
                                            request.participant = 1'000;
                                            return true;
                                          }),
              Contains(HasSubstr("an unknown participant")));
  EXPECT_THAT(
      ErrorsAfter<RequestHandled>(
          run,
          [](RequestHandled& request) {
            const bool is_quote =
                request.participant == kMaker && request.reject_reason == 0 &&
                MessageType{request.message_type} == MessageType::kMassQuote;
            request.message_type =
                static_cast<std::uint8_t>(MessageType::kDeleteAllQuotes);
            return is_quote;
          }),
      Contains(HasSubstr("a quote appears")));
  const auto trade = std::ranges::find_if(run.records, [](const Record& r) {
    return r.type == RecordType::kMatch &&
           BodyOf<MatchMade>(r).resting_participant == kMaker;
  });
  ASSERT_NE(trade, run.records.end());
  EXPECT_THAT(Verify(run,
                     [&](Record& record) {
                       if (record.actor == trade->actor &&
                           record.number + 1 == trade->number) {
                         Replace(record,
                                 RequestHandled{
                                     .participant = kMaker,
                                     .message_type = static_cast<std::uint8_t>(
                                         MessageType::kDeleteAllQuotes)});
                       }
                       return true;
                     })
                  .errors(),
              Contains(HasSubstr("a quote trades")));
  EXPECT_THAT(ErrorsAfter<MatchMade>(run,
                                     [](MatchMade& match) {
                                       match.price =
                                           Price(match.price.units() + 50);
                                       return match.instrument == kFutureId;
                                     }),
              Contains(StartsWith("trades")));
  EXPECT_THAT(ErrorsAfter<MatchMade>(run,
                                     [](MatchMade& match) {
                                       match.incoming_participant =
                                           match.resting_participant;
                                       return true;
                                     }),
              Contains(HasSubstr("traded with itself")));
  EXPECT_THAT(Verify(run,
                     [](Record& record) {
                       if (record.type != RecordType::kMakerStateChange)
                         return true;
                       Replace(record, KillSwitch{.reason = 2});
                       return true;
                     })
                  .errors(),
              Contains(StartsWith("kill_switch")));
  // Everything happens at once.
  EXPECT_THAT(Verify(run,
                     [](Record& record) {
                       record.time = kSecond;
                       return true;
                     })
                  .errors(),
              Contains(StartsWith("limit")));
}

}  // namespace
}  // namespace strikeline
