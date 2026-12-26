#include "sim/faults.h"

#include <algorithm>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "base/time.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace strikeline {
namespace {

using ::testing::HasSubstr;

std::string ErrorOf(const char* text) {
  std::vector<Fault> faults;
  return ReadFaults(text, faults);
}

TEST(Faults, ReadsWhatItDescribes) {
  const std::vector<Fault> faults = {
      {.start = 207'200'000,
       .type = FaultType::kLostOnBoth,
       .line_a = true,
       .line_b = true,
       .count = 1},
      {.start = 1, .type = FaultType::kDeadLine, .line_b = true, .duration = 7},
      {.start = 2,
       .type = FaultType::kRepeatOrDelay,
       .line_a = true,
       .duration = 5},
      {.start = 3,
       .type = FaultType::kRepeatOrDelay,
       .line_a = true,
       .count = 2},
      {.start = 4, .type = FaultType::kCut, .count = 100},
      {.start = 5, .type = FaultType::kRestart},
      {.start = 6, .type = FaultType::kSnapshot}};
  std::string text;
  for (const Fault& fault : faults) text += Describe(fault) + "\n";
  std::vector<Fault> read;
  EXPECT_EQ(ReadFaults(text, read), "");
  EXPECT_EQ(read, faults);
  EXPECT_EQ(Describe(faults[0]), "207200000ns, F2, ab, 1");
  EXPECT_EQ(Describe(faults[5]), "5ns, F12, -, -");
}

TEST(Faults, NamesTheLineOfAnError) {
  EXPECT_THAT(ErrorOf("1ms, F1, a, 1\n1ms, F1, a"), HasSubstr("line 2: "));
  EXPECT_THAT(ErrorOf("1, F1, a, 1"), HasSubstr("with a unit"));
  EXPECT_THAT(ErrorOf("1ms, F14, a, 1"), HasSubstr("unknown fault 'F14'"));
  EXPECT_THAT(ErrorOf("1ms, F1, c, 1"), HasSubstr("not one of"));
  EXPECT_THAT(ErrorOf("1ms, F1, ab, 1"), HasSubstr("cannot have the lines"));
  EXPECT_THAT(ErrorOf("1ms, F2, a, 1"), HasSubstr("cannot have the lines"));
  EXPECT_THAT(ErrorOf("1ms, F1, -, 1"), HasSubstr("cannot have the lines"));
  EXPECT_THAT(ErrorOf("1ms, F8, a, 1ms"), HasSubstr("cannot have the lines"));
  EXPECT_THAT(ErrorOf("1ms, F1, a, 0"), HasSubstr("out of range"));
  EXPECT_THAT(ErrorOf("1ms, F1, a, 1ms"), HasSubstr("not a count"));
  EXPECT_THAT(ErrorOf("1ms, F5, a, 0ms"), HasSubstr("out of range"));
  EXPECT_EQ(ErrorOf("1ms, F5, a, 1000000s"), "");
  EXPECT_THAT(ErrorOf("1ms, F5, a, 1000001s"), HasSubstr("out of range"));
  EXPECT_THAT(ErrorOf("1ms, F5, a, 1"), HasSubstr("with a unit"));
  EXPECT_THAT(ErrorOf("1ms, F12, -, 1"), HasSubstr("has no size"));
}

TEST(Faults, ProfilesDrawTheirFaults) {
  constexpr TimeNs kDuration = 20 * kSecond;
  EXPECT_TRUE(DrawFaults("calm", 1, kDuration).empty());
  EXPECT_EQ(DrawFaults("hostile", 5, kDuration),
            DrawFaults("hostile", 5, kDuration));
  std::map<FaultType, int> lossy;
  std::map<FaultType, int> hostile;
  std::int64_t longest_burst = 0;
  for (std::uint64_t seed = 1; seed <= 2'000; ++seed) {
    for (const Fault& fault : DrawFaults("lossy", seed, kDuration))
      ++lossy[fault.type];
    const std::vector<Fault> faults = DrawFaults("hostile", seed, kDuration);
    ASSERT_GE(faults.size(), 1u);
    ASSERT_LE(faults.size(), 10u);
    ASSERT_TRUE(std::ranges::is_sorted(faults, {}, &Fault::start));
    for (const Fault& fault : faults) {
      ++hostile[fault.type];
      ASSERT_LT(fault.start, kDuration / 2);
      // Each is one that a file may contain.
      std::vector<Fault> read;
      ASSERT_EQ(ReadFaults(Describe(fault), read), "");
      ASSERT_EQ(read[0], fault);
      if (fault.type == FaultType::kBurst)
        longest_burst = std::max(longest_burst, fault.count);
    }
  }
  EXPECT_EQ(lossy.size(), 6u);
  EXPECT_FALSE(lossy.contains(FaultType::kDeadLines));
  EXPECT_FALSE(lossy.contains(FaultType::kRestart));
  EXPECT_EQ(hostile.size(), 12u);
  for (const auto& [type, count] : hostile)
    EXPECT_NEAR(count, 917, 150) << static_cast<int>(type);
  EXPECT_LE(longest_burst, 200);
  EXPECT_GT(longest_burst, 190);
}

// A market maker with another source of the volatility has the same faults, so
// that the two can be compared.
TEST(Faults, OnlyAFitCanHaveNoResults) {
  constexpr TimeNs kDuration = 20 * kSecond;
  int count = 0;
  TimeNs longest = 0;
  for (std::uint64_t seed = 1; seed <= 2'000; ++seed) {
    std::vector<Fault> faults =
        DrawFaults("hostile", seed, kDuration, /*fits=*/true);
    ASSERT_TRUE(std::ranges::is_sorted(faults, {}, &Fault::start));
    for (const Fault& fault : faults) {
      if (fault.type != FaultType::kNoFit) continue;
      ++count;
      longest = std::max(longest, fault.duration);
      ASSERT_LT(fault.start, kDuration / 2);
      std::vector<Fault> read;
      ASSERT_EQ(ReadFaults(Describe(fault), read), "");
      ASSERT_EQ(read[0], fault);
    }
    std::erase_if(faults,
                  [](const Fault& f) { return f.type == FaultType::kNoFit; });
    ASSERT_EQ(faults, DrawFaults("hostile", seed, kDuration));
    ASSERT_EQ(DrawFaults("lossy", seed, kDuration, /*fits=*/true),
              DrawFaults("lossy", seed, kDuration));
  }
  EXPECT_NEAR(count, 1'000, 100);
  EXPECT_LE(longest, 5 * kSecond);
  EXPECT_GT(longest, 4'900 * kMillisecond);
}

TEST(Faults, ShrinksToTheFaultsThatAreNeeded) {
  std::vector<Fault> faults;
  faults.reserve(10);
  for (TimeNs i = 0; i < 10; ++i) faults.push_back({.start = i});
  int runs = 0;
  // Fails with the faults 3 and 7 together, or with 5 and 6.
  const auto fails = [&runs](const std::vector<Fault>& some) {
    ++runs;
    const auto has = [&some](TimeNs start) {
      return std::ranges::count(some, start, &Fault::start) > 0;
    };
    return (has(3) && has(7)) || (has(5) && has(6));
  };
  const std::vector<Fault> left = ShrinkFaults(faults, fails);
  ASSERT_EQ(left.size(), 2u);
  EXPECT_TRUE(fails(left));
  EXPECT_LT(runs, 40);
}

}  // namespace
}  // namespace strikeline
