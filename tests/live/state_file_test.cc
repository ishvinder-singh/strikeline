#include "live/state_file.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <initializer_list>
#include <string>
#include <vector>

#include "base/types.h"
#include "exchange/exchange.h"
#include "live/file.h"
#include "protocol/order_messages.h"
#include "protocol/wire.h"

namespace strikeline {
namespace {

Fill FillWith(std::uint32_t seq) {
  return {.header = HeaderFor<Fill>(seq, 1'000 + seq),
          .trade_id = 100 + seq,
          .price = Price(2'000),
          .qty = 1 + static_cast<Qty>(seq % 5),
          .instrument = 17,
          .side = Side::kAsk};
}

// The same fills as those of FillWith, in every byte.
testing::Matcher<std::vector<Fill>> FillsAre(
    std::initializer_list<std::uint32_t> numbers) {
  std::vector<testing::Matcher<Fill>> expected;
  for (const std::uint32_t seq : numbers) {
    expected.push_back(testing::ResultOf(
        [seq](const Fill& fill) {
          return std::ranges::equal(AsBytes(fill), AsBytes(FillWith(seq)));
        },
        testing::IsTrue()));
  }
  return testing::ElementsAreArray(expected);
}

class StateFileTest : public ::testing::Test {
 protected:
  void SetUp() override { std::filesystem::remove(path_); }
  [[nodiscard]] ExchangeState Read() const {
    const MappedFile file(path_);
    return ReadExchangeState(file.bytes());
  }

  const std::string path_ =
      (std::filesystem::path(::testing::TempDir()) /
       ::testing::UnitTest::GetInstance()->current_test_info()->name())
          .string();
};

TEST_F(StateFileTest, KeepsWhatTheNextProcessNeeds) {
  Exchange::KeptState kept{.session_id = 5, .last_seq = 9, .fills = {}};
  kept.fills = {FillWith(3), FillWith(7)};
  {
    StateFile first(path_, {});
    first.Save(kept);
    first.SaveNumbers(kept);
  }
  // The next process has the old fills already, and does not write them again.
  ExchangeState state = Read();
  EXPECT_EQ(state.epoch, 1);
  EXPECT_EQ(state.kept.session_id, 5u);
  EXPECT_EQ(state.kept.last_seq, 9u);
  EXPECT_THAT(state.kept.fills, FillsAre({3, 7}));
  StateFile second(path_, state);
  state.kept.session_id = 6;
  state.kept.fills.push_back(FillWith(12));
  second.Save(state.kept);
  second.Save(state.kept);

  // It was killed. The number of its last message is lost, but not those of the
  // fill and the session.
  state = Read();
  EXPECT_EQ(state.epoch, 2);
  EXPECT_EQ(state.kept.session_id, 6u);
  EXPECT_EQ(state.kept.last_seq, 12u);
  EXPECT_THAT(state.kept.fills, FillsAre({3, 7, 12}));
}

// A process can be killed between two pages of the file, or the disk can be
// full.
TEST_F(StateFileTest, ContinuesAfterAnEntryThatIsCutOff) {
  Exchange::KeptState kept;
  kept.fills = {FillWith(3), FillWith(7)};
  StateFile(path_, {}).Save(kept);
  std::filesystem::resize_file(path_, std::filesystem::file_size(path_) - 1);

  ExchangeState state = Read();
  EXPECT_THAT(state.kept.fills, FillsAre({3}));
  StateFile second(path_, state);
  state.kept.fills.push_back(FillWith(12));
  second.Save(state.kept);

  state = Read();
  EXPECT_EQ(state.epoch, 2);
  EXPECT_THAT(state.kept.fills, FillsAre({3, 12}));
}

}  // namespace
}  // namespace strikeline
