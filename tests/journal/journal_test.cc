#include "journal/journal.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <ios>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "base/time.h"
#include "base/types.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "journal/records.h"

namespace strikeline {
namespace {

constexpr std::string_view kCommit = "0123456789abcdef0123456789abcdef01234567";
constexpr std::string_view kConfig = "[world]\nseed = 7\n";

// One record of every type, with a different value in every field.
std::vector<Record> OneOfEach() {
  constexpr Actor kWorld = Actor::kWorld;
  constexpr Actor kExchange = Actor::kExchange;
  constexpr Actor kHotPath = Actor::kHotPath;
  constexpr Actor kFitPath = Actor::kFitPath;
  return {
      MakeRecord(0, kWorld,
                 FutureMove{.old_value = Price(500'025),
                            .new_value = Price(499'975),
                            .packet = std::uint64_t{1} << 40}),
      MakeRecord(1, kWorld, SurfaceChange{.factor = 0.1 + 0.2}),
      MakeRecord(2, kWorld,
                 TraderOrder{.participant = 3,
                             .price = Price(-10),
                             .qty = 5,
                             .instrument = 512,
                             .side = Side::kAsk,
                             .trader = TraderKind::kSniper}),
      MakeRecord(3, kExchange,
                 RequestHandled{.participant = 1,
                                .seq = 4'000'000'000,
                                .window_used = 25,
                                .message_type = 3,
                                .reject_reason = 9,
                                .rejected_sides = 40'000}),
      MakeRecord(4, kExchange,
                 QuoteChange{.order_id = ~std::uint64_t{0},
                             .participant = 1,
                             .price = Price(12'880),
                             .open_qty = 10,
                             .instrument = 2,
                             .side = Side::kAsk}),
      MakeRecord(5, kExchange,
                 MatchMade{.trade_id = 11,
                           .resting_participant = 1,
                           .incoming_participant = 2,
                           .price = Price(10'240),
                           .qty = 3,
                           .instrument = 4,
                           .incoming_side = Side::kAsk,
                           .resting_is_quote = 1}),
      MakeRecord(6, kExchange,
                 ProtectionActed{.participant = 1, .deleted_quotes = 396}),
      MakeRecord(7, kExchange,
                 ConnectionChange{.participant = 1, .is_open = 1}),
      MakeRecord(8, kExchange, EpochStarted{.epoch = 2}),
      MakeRecord(9, kExchange, PacketSent{.seq = 12}),
      MakeRecord(
          10, kHotPath,
          PacketReceived{
              .seq = 12, .channel = Product::kFuture, .stream = 1, .kind = 2}),
      MakeRecord(
          11, kHotPath,
          GapOpened{.next_seq = 13, .epoch = 2, .channel = Product::kFuture}),
      MakeRecord(
          12, kFitPath,
          GapClosed{.next_seq = 14, .epoch = 2, .channel = Product::kOptions}),
      MakeRecord(13, kHotPath,
                 SilenceStarted{
                     .next_seq = 15, .epoch = 2, .channel = Product::kFuture}),
      MakeRecord(14, kFitPath,
                 SnapshotInstalled{
                     .next_seq = 16, .epoch = 2, .channel = Product::kOptions}),
      MakeRecord(kNever, kHotPath,
                 Audit{.last_seq = 17,
                       .digest = 0x8000'0000'0000'0001,
                       .epoch = 2,
                       .channel = Product::kFuture}),
      MakeRecord(18, kHotPath,
                 Repriced{.packet = 12, .future = Price(499'025)}),
      MakeRecord(19, kHotPath,
                 PolicyRun{.urgent = 6,
                           .available = 2,
                           .messages = 1,
                           .policy = 3,
                           .deletes_all = 1}),
      MakeRecord(
          20, kHotPath,
          RequestSent{
              .packet = 12, .seq = 5, .available = 7, .message_type = 4}),
      MakeRecord(21, kHotPath,
                 QuoteSent{.seq = 6,
                           .bid_price = Price(12'880),
                           .bid_qty = 10,
                           .ask_price = Price(13'010),
                           .ask_qty = 9,
                           .instrument = 1,
                           .sides = 3}),
      MakeRecord(22, kHotPath,
                 ResponseReceived{.seq = 7,
                                  .request_seq = 8,
                                  .position = -10,
                                  .instrument = 6,
                                  .message_type = 72,
                                  .code = 3}),
      MakeRecord(23, kHotPath, MakerStateChange{.state = 5}),
      MakeRecord(24, kHotPath,
                 PriceBlocked{.value = 12'949.25,
                              .price = Price(20'000),
                              .instrument = 1,
                              .side = Side::kAsk}),
      MakeRecord(25, kHotPath,
                 HedgeSent{.net_delta = -26.5,
                           .price = Price(499'100),
                           .qty = 27,
                           .side = Side::kAsk}),
      MakeRecord(26, kHotPath, KillSwitch{.reason = 2}),
      MakeRecord(26, Actor::kFitPath,
                 FitDone{.future = 499'987.5,
                         .error = 1e-12,
                         .packet = std::uint64_t{1} << 40,
                         .doubtful_fits = 3,
                         .options = 33,
                         .expiry = 2,
                         .outcome = FitOutcome::kButterflyArbitrage}),
      MakeRecord(26, Actor::kFitPath,
                 CurveAccepted{.a = -0.001,
                               .b = 0.5,
                               .rho = -0.75,
                               .m = 0.125,
                               .sigma = 0.1,
                               .expiry = 1}),
      MakeRecord(
          26, Actor::kFitPath,
          FitPoint{
              .k = -0.25, .variance = 0.0125, .weight = 1'500.5, .expiry = 1}),
      MakeRecord(27, kExchange,
                 PacketTiming{.seq = 90, .due = -5, .sending = 28}),
      MakeRecord(28, kHotPath,
                 ReactionTiming{.packet = 90,
                                .priced = 700,
                                .first_sent = 900,
                                .last_sent = 1'100,
                                .last_request = 41,
                                .messages = 2}),
      MakeRecord(29, kHotPath,
                 Losses{.records = 1,
                        .wire_log_entries = 2,
                        .packets_dropped = 3,
                        .packets_not_sent = 4}),
      MakeRecord(30, kHotPath,
                 FeedReceived{.receiver = static_cast<std::uint64_t>(
                                  ReceiverKind::kAfXdpZeroCopy),
                              .seen = 16,
                              .received = 10,
                              .rejected = 1,
                              .unread = 2,
                              .dropped = 3})};
}

std::vector<std::byte> Write(const std::vector<Record>& records,
                             std::uint64_t seed = 7,
                             std::string_view commit = kCommit) {
  JournalWriter writer(Program::kSim, seed, commit, kConfig);
  for (const Record& record : records) writer.Append(record);
  return {writer.bytes().begin(), writer.bytes().end()};
}

TEST(Journal, ReadsWhatItWrote) {
  const std::vector<Record> records = OneOfEach();
  const std::vector<std::byte> file = Write(records);
  const auto reader = JournalReader::Open(file);
  if (!reader) FAIL() << "refused";
  EXPECT_EQ(reader->header().seed, 7u);
  EXPECT_EQ(reader->header().program, Program::kSim);
  EXPECT_THAT(reader->header().commit, testing::ElementsAreArray(kCommit));
  EXPECT_EQ(reader->config(), kConfig);
  ASSERT_EQ(reader->size(), records.size());
  EXPECT_EQ(Describe((*reader)[0]),
            "0 world #1 FutureMove old_value=500025 new_value=499975 "
            "packet=1099511627776");
  EXPECT_EQ(Describe((*reader)[1]),
            "1 world #2 SurfaceChange factor=0.30000000000000004");
  // Every actor counts its own records.
  EXPECT_EQ(Describe((*reader)[3]),
            "3 exchange #1 RequestHandled participant=1 seq=4000000000 "
            "window_used=25 message_type=3 reject_reason=9 "
            "rejected_sides=40000");
  EXPECT_EQ(BodyOf<MatchMade>((*reader)[5]).trade_id, 11u);
}

TEST(Journal, ReadsAFileThatEndsWithinARecord) {
  const std::vector<std::byte> file = Write(OneOfEach());
  const std::size_t start = sizeof(JournalHeader) + kConfig.size();
  for (std::size_t length = 0; length <= file.size(); ++length) {
    const auto reader = JournalReader::Open(std::span(file).first(length));
    ASSERT_EQ(reader.has_value(), length >= start) << length;
    if (reader) {
      ASSERT_EQ(reader->size(), (length - start) / sizeof(Record));
    }
  }
}

TEST(Journal, RefusesOtherFiles) {
  std::vector<std::byte> file = Write({});
  file[0] ^= std::byte{1};  // the magic number
  EXPECT_FALSE(JournalReader::Open(file));
  file = Write({});
  file[8] ^= std::byte{1};  // the version
  EXPECT_FALSE(JournalReader::Open(file));
}

TEST(Journal, HashIgnoresHeader) {
  const std::vector<Record> records = OneOfEach();
  const std::uint64_t hash = HashJournal(Write(records));
  EXPECT_EQ(HashJournal(Write(records, 8, "another commit")), hash);
  std::vector<Record> changed = records;
  changed.back().body.back() ^= std::byte{1};
  EXPECT_NE(HashJournal(Write(changed)), hash);
  changed = records;
  std::swap(changed[0], changed[1]);
  EXPECT_NE(HashJournal(Write(changed)), hash);
}

TEST(Journal, DescribesUnknownRecords) {
  const Record record{
      .time = 5, .type = RecordType{999}, .actor = Actor{77}, .number = 1};
  EXPECT_EQ(Describe(record), "5 actor 77 #1 type 999");
}

void DescribeAll(const JournalReader& reader, std::ofstream& file) {
  for (std::size_t i = 0; i < reader.size(); ++i)
    file << Describe(reader[i]) << "\n";
}

// If SL_JOURNAL_DUMP names a directory, leaves there what
// scripts/check_journal_reader.py compares with the reader in Python.
TEST(Journal, HasALayoutForEveryType) {
  const std::vector<Record> records = OneOfEach();
  std::string text;
  for (std::size_t i = 0; i < records.size(); ++i) {
    text += Describe(records[i]) + "\n";
    EXPECT_THAT(Describe(records[i]), testing::Not(testing::HasSubstr("type ")))
        << i;
  }
  // NOLINTNEXTLINE(concurrency-mt-unsafe): nothing changes the environment.
  const char* const directory = std::getenv("SL_JOURNAL_DUMP");
  if (directory == nullptr) return;
  const std::string path = directory;
  const std::vector<std::byte> file = Write(records);
  std::ofstream(path + "/format.json") << JournalFormat();
  std::ofstream journal(path + "/sample.journal", std::ios::binary);
  for (const std::byte byte : file) journal.put(static_cast<char>(byte));
  std::ofstream described(path + "/sample.txt");
  const auto reader = JournalReader::Open(file);
  if (reader) DescribeAll(*reader, described);
}

}  // namespace
}  // namespace strikeline
