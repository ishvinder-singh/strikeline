#include "live/state_file.h"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <ios>
#include <iterator>
#include <span>
#include <string>

#include "exchange/exchange.h"
#include "protocol/order_messages.h"

namespace strikeline {
namespace {

Fill FillWith(std::uint32_t seq) {
  Fill fill;
  fill.header.seq = seq;
  fill.trade_id = 100 + seq;
  return fill;
}

class StateFileTest : public ::testing::Test {
 protected:
  void SetUp() override { std::filesystem::remove(path_); }
  // Without the last `missing` bytes.
  [[nodiscard]] ExchangeState Read(std::size_t missing = 0) const {
    std::ifstream file(path_, std::ios::binary);
    const std::string content{std::istreambuf_iterator<char>(file), {}};
    const auto bytes = std::as_bytes(std::span(content));
    return ReadExchangeState(bytes.first(bytes.size() - missing));
  }

  const std::string path_ =
      (std::filesystem::path(::testing::TempDir()) / "state_file_test")
          .string();
};

TEST_F(StateFileTest, KeepsWhatTheNextProcessNeeds) {
  Exchange::KeptState kept{.session_id = 5, .last_seq = 9, .fills = {}};
  kept.fills = {FillWith(3), FillWith(7)};
  StateFile(path_, 1).Save(kept);

  // The next process has the old fills already, and does not write them again.
  ExchangeState state = Read();
  EXPECT_EQ(state.epoch, 1);
  EXPECT_EQ(state.kept.session_id, 5u);
  EXPECT_EQ(state.kept.last_seq, 9u);
  ASSERT_EQ(state.kept.fills.size(), 2u);
  StateFile second(path_, 2);
  second.SkipFills(state.kept.fills.size());
  state.kept.fills.push_back(FillWith(12));
  second.SaveFills(state.kept);
  second.SaveFills(state.kept);

  // It was killed, so its numbers are not there, but those of the fill are.
  state = Read();
  EXPECT_EQ(state.epoch, 2);
  EXPECT_EQ(state.kept.session_id, 5u);
  EXPECT_EQ(state.kept.last_seq, 12u);
  ASSERT_EQ(state.kept.fills.size(), 3u);
  EXPECT_EQ(state.kept.fills[1].trade_id, 107u);
  EXPECT_EQ(state.kept.fills[2].trade_id, 112u);
}

TEST_F(StateFileTest, LeavesOutAnEntryThatIsCutOff) {
  Exchange::KeptState kept{.session_id = 5, .last_seq = 9, .fills = {}};
  kept.fills = {FillWith(3), FillWith(7)};
  StateFile(path_, 1).SaveFills(kept);
  const ExchangeState state = Read(1);
  EXPECT_EQ(state.epoch, 1);
  EXPECT_EQ(state.kept.fills.size(), 1u);
}

}  // namespace
}  // namespace strikeline
