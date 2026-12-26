#include "apps/journal_files.h"

#include <gtest/gtest.h>

#include <cstddef>
#include <filesystem>
#include <fstream>
#include <ios>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "apps/scenario.h"
#include "base/time.h"
#include "base/types.h"
#include "journal/journal.h"
#include "journal/records.h"
#include "sim/maker_client.h"
#include "sim/results.h"
#include "sim/simulator.h"
#include "view/view_state.h"

namespace strikeline {
namespace {

class JournalFilesTest : public ::testing::Test {
 protected:
  static void Append(const std::string& path,
                     std::span<const std::byte> bytes) {
    std::ofstream file(path, std::ios::binary | std::ios::app);
    file.write(reinterpret_cast<const char*>(bytes.data()),
               static_cast<std::streamsize>(bytes.size()));
  }

  void SetUp() override { TearDown(); }
  void TearDown() override {
    std::filesystem::remove(world_);
    std::filesystem::remove(maker_);
  }

  // CTest runs several tests at the same time, so each has its own files.
  const std::string world_ =
      (std::filesystem::path(::testing::TempDir()) /
       ::testing::UnitTest::GetInstance()->current_test_info()->name())
          .string();
  const std::string maker_ = world_ + "_maker";
};

SimInput Input() {
  return ReadScenario(SL_SOURCE_DIR "/scenarios/stress.ini",
                      {"world.duration=3s", "maker.half_spread=70"});
}

LiveInput LiveDefaults() {
  LiveInput input;
  input.live.feed_port = 21'000;
  input.live.order_port = 21'010;
  return input;
}

std::string ErrorOf(const std::vector<std::string>& paths) {
  try {
    const JournalFiles files(paths);
  } catch (const UserError& error) {
    return error.what();
  }
  return "";
}

TEST_F(JournalFilesTest, ShowTheJournalOfASimulation) {
  const SimInput input = Input();
  MakerClient client(input.config);
  Simulator simulator(input, client);
  simulator.Run();
  const auto journal = JournalReader::Open(simulator.journal());
  if (!journal) FAIL() << "unreadable";
  Append(world_, simulator.journal());
  JournalFiles files({world_});
  files.Update(0);
  EXPECT_FALSE(files.is_live());
  EXPECT_EQ(files.run().left_out(), 0);
  EXPECT_EQ(files.run().StateAt(files.run().end()).results,
            ComputeResults(input.config, *journal));

  // Another simulation with the same file name changes nothing.
  const TimeNs end = files.run().end();
  Append(world_, std::vector<std::byte>(5 * sizeof(Record)));
  files.Update(1);
  EXPECT_EQ(files.run().left_out(), 0);
  EXPECT_EQ(files.run().end(), end);
}

// A live run writes its records in pieces that end anywhere.
TEST_F(JournalFilesTest, FollowTwoGrowingJournals) {
  const SimInput input = Input();
  MakerClient client(input.config);
  Simulator simulator(input, client);
  simulator.Run();
  const auto journal = JournalReader::Open(simulator.journal());
  if (!journal) FAIL() << "unreadable";

  LiveInput live = LiveDefaults();
  live.scenario = input;
  const std::string config = WriteConfig(live);
  live.scenario.config.maker = {};
  const std::string config_of_world = WriteConfig(live);
  Append(world_, MakeFileStart(JournalHeader::kMagic, Program::kLiveWorld, 1,
                               "", config_of_world));
  Append(maker_, MakeFileStart(JournalHeader::kMagic, Program::kLiveMaker, 1,
                               "", config));
  std::vector<Record> of_world;
  std::vector<Record> of_maker;
  for (std::size_t i = 0; i < journal->size(); ++i) {
    const Record record = (*journal)[i];
    const bool is_world =
        record.actor == Actor::kWorld || record.actor == Actor::kExchange;
    (is_world ? of_world : of_maker).push_back(record);
  }

  JournalFiles files({maker_, world_});  // in any order
  EXPECT_TRUE(files.is_live());
  EXPECT_EQ(files.run().config().maker.half_spread, 70);
  constexpr std::size_t kPieces = 101;
  TimeNs shown = 0;
  for (std::size_t i = 0; i < kPieces; ++i) {
    for (const auto& [path, records] :
         {std::pair(&world_, &of_world), std::pair(&maker_, &of_maker)}) {
      const auto bytes = std::as_bytes(std::span(*records));
      const std::size_t begin = bytes.size() * i / kPieces;
      const std::size_t end = bytes.size() * (i + 1) / kPieces;
      Append(*path, bytes.subspan(begin, end - begin));
    }
    files.Update(static_cast<TimeNs>(i) * kMillisecond);
    EXPECT_GE(files.run().end(), shown);
    shown = files.run().end();
  }
  EXPECT_GT(shown, 2 * kSecond);
  EXPECT_EQ(files.left_out(), 0);
  const Record impossible = MakeRecord(-1, Actor::kHotPath, PolicyRun{});
  Append(maker_, std::as_bytes(std::span(&impossible, 1)));
  files.Update(kSecond);
  EXPECT_EQ(files.left_out(), 1);
  EXPECT_LT(files.run().end(), of_world.back().time);
  // The programs have ended.
  files.Update(4 * kSecond);
  EXPECT_GE(files.run().end(), of_world.back().time);
  const MakerResults expected = ComputeResults(input.config, *journal);
  const MakerResults results = files.run().StateAt(files.run().end()).results;
  EXPECT_EQ(results.ordinary_trades, expected.ordinary_trades);
  EXPECT_EQ(results.sniper_edge, expected.sniper_edge);
  EXPECT_EQ(results.fits, expected.fits);
  EXPECT_EQ(results.episodes, expected.episodes);
}

// It would hide everything before it.
TEST_F(JournalFilesTest, LeaveOutARecordFromAfterTheEnd) {
  LiveInput input = LiveDefaults();
  input.scenario = Input();
  Append(world_, MakeFileStart(JournalHeader::kMagic, Program::kSim, 1, "",
                               WriteConfig(input)));
  std::vector<Record> records;
  for (const TimeNs time : {TimeNs{0}, 1'000 * kSecond, 2 * kSecond}) {
    records.push_back(MakeRecord(time, Actor::kWorld,
                                 FutureMove{.new_value = Price(500'000)}));
  }
  Append(world_, std::as_bytes(std::span(records)));
  JournalFiles files({world_});
  files.Update(0);
  EXPECT_EQ(files.left_out(), 1);
  EXPECT_EQ(files.run().end(), 3 * kSecond);
  EXPECT_EQ(files.run().history().moves.size(), 2u);
}

// A live program that starts again with the same settings empties its journal.
TEST_F(JournalFilesTest, NoticeANewFileWithTheSameName) {
  const auto start = MakeFileStart(JournalHeader::kMagic, Program::kLiveWorld,
                                   1, "", WriteConfig(LiveDefaults()));
  Append(world_, start);
  Append(world_, std::vector<std::byte>(5 * sizeof(Record)));
  Append(maker_, MakeFileStart(JournalHeader::kMagic, Program::kLiveMaker, 1,
                               "", WriteConfig(LiveDefaults())));
  JournalFiles files({world_, maker_});
  files.Update(0);
  std::filesystem::resize_file(world_, start.size());
  try {
    files.Update(1);
    FAIL() << "accepted";
  } catch (const UserError& error) {
    EXPECT_EQ(std::string(error.what()), world_ + " was written anew");
  }
}

TEST_F(JournalFilesTest, RefuseWhatIsNoRun) {
  const std::string what_to_give =
      "give the journal of a simulation, or those of sl_world and sl_maker";
  EXPECT_EQ(ErrorOf({}), what_to_give);
  EXPECT_EQ(ErrorOf({world_}), "cannot read " + world_);
  Append(world_, std::vector<std::byte>(100));
  EXPECT_EQ(ErrorOf({world_}), world_ + " is not a journal");
  Append(maker_, MakeFileStart(JournalHeader::kMagic, Program::kLiveMaker, 1,
                               "", WriteConfig(LiveDefaults())));
  EXPECT_EQ(ErrorOf({maker_}), what_to_give);
  EXPECT_EQ(ErrorOf({maker_, maker_}), what_to_give);
}

}  // namespace
}  // namespace strikeline
