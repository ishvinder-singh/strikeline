// The tool does not know that <csignal> declares SIGXFSZ.
// NOLINTBEGIN(misc-include-cleaner)

#include "live/recorder.h"

#include <gtest/gtest.h>
#include <sys/resource.h>

#include <csignal>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <span>
#include <string>
#include <system_error>
#include <thread>

#include "journal/journal.h"
#include "journal/records.h"

namespace strikeline {
namespace {

std::string PathOf(const std::string& name) {
  return (std::filesystem::path(::testing::TempDir()) / name).string();
}

TEST(Recorder, WritesEverythingBeforeItEnds) {
  constexpr std::uint32_t kRecords = 10'000;
  const std::string path = PathOf("recorder_test.slj");
  JournalRing ring(1 << 14);
  Recorder recorder({.journal = path,
                     .wire_logs = {},
                     .program = Program::kLiveWorld,
                     .seed = 7,
                     .commit = "abc",
                     .config = "text"},
                    {&ring});
  for (std::uint32_t i = 0; i < kRecords; ++i)
    ring.Write(MakeRecord(i, Actor::kExchange, EpochStarted{.epoch = i}));
  ring.WriteLast(MakeRecord(kRecords, Actor::kExchange, Losses{}));
  recorder.Finish();

  std::ifstream file(path, std::ios::binary);
  const std::string content{std::istreambuf_iterator<char>(file), {}};
  const auto journal = JournalReader::Open(std::as_bytes(std::span(content)));
  if (!journal) FAIL() << "not a journal";
  const JournalReader& records = *journal;
  ASSERT_EQ(records.size(), kRecords + 1);
  for (std::uint32_t i = 0; i < kRecords; ++i) {
    EXPECT_EQ(records[i].number, i + 1);
    EXPECT_EQ(BodyOf<EpochStarted>(records[i]).epoch, i);
  }
  EXPECT_EQ(records[kRecords].type, RecordType::kLosses);
}

// The last record shows that a process has ended in order.
TEST(Recorder, WritesTheLastRecordOfTheFirstRingLast) {
  constexpr std::uint32_t kRecords = 3'000;
  const std::string path = PathOf("recorder_test_two.slj");
  for (int run = 0; run < 50; ++run) {
    JournalRing first(1 << 12);
    JournalRing second(1 << 12);
    Recorder recorder({.journal = path,
                       .wire_logs = {},
                       .program = Program::kLiveMaker,
                       .seed = 7,
                       .commit = "abc",
                       .config = ""},
                      {&first, &second});
    std::thread other([&second] {
      for (std::uint32_t i = 0; i < kRecords; ++i)
        second.WriteLast(MakeRecord(i, Actor::kFitPath, EpochStarted{}));
    });
    first.WriteLast(MakeRecord(0, Actor::kHotPath, EpochStarted{}));
    other.join();
    first.WriteLast(MakeRecord(kRecords, Actor::kHotPath, Losses{}));
    recorder.Finish();

    std::ifstream file(path, std::ios::binary);
    const std::string content{std::istreambuf_iterator<char>(file), {}};
    const auto journal = JournalReader::Open(std::as_bytes(std::span(content)));
    if (!journal) FAIL() << "not a journal";
    const JournalReader& records = *journal;
    ASSERT_EQ(records.size(), kRecords + 2);
    ASSERT_EQ(records[kRecords + 1].type, RecordType::kLosses);
  }
}

// The thread that trades must not wait for a disk that is full.
TEST(Recorder, KeepsEmptyingTheRingAfterAnError) {
  const auto old_handler = std::signal(SIGXFSZ, SIG_IGN);
  rlimit old_limit{};
  ASSERT_EQ(getrlimit(RLIMIT_FSIZE, &old_limit), 0);
  rlimit limit = old_limit;
  limit.rlim_cur = 1'000;
  ASSERT_EQ(setrlimit(RLIMIT_FSIZE, &limit), 0);
  {
    JournalRing ring(64);
    Recorder recorder({.journal = PathOf("recorder_test_full.slj"),
                       .wire_logs = {},
                       .program = Program::kLiveWorld,
                       .seed = 7,
                       .commit = "abc",
                       .config = ""},
                      {&ring});
    for (int i = 0; i < 1'000; ++i)
      ring.WriteLast(MakeRecord(i, Actor::kExchange, EpochStarted{}));
    EXPECT_THROW(recorder.Finish(), std::system_error);
  }
  setrlimit(RLIMIT_FSIZE, &old_limit);
  std::signal(SIGXFSZ, old_handler);
}

}  // namespace
}  // namespace strikeline

// NOLINTEND(misc-include-cleaner)
