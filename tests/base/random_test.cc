#include "base/random.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <set>

#include "base/hash.h"
#include "gtest/gtest.h"
#include "tests/seeds.h"

namespace strikeline {
namespace {

TEST(Random, MatchesPublishedGenerators) {
  std::uint64_t state = 0;
  EXPECT_EQ(SplitMix64(state), 0xe220a8397b1dcdafu);
  EXPECT_EQ(SplitMix64(state), 0x6e789e6aa1b965f4u);
  EXPECT_EQ(SplitMix64(state), 0x06c45d188009454fu);

  Random random(std::array<std::uint64_t, 4>{1, 2, 3, 4});
  EXPECT_EQ(random.Next(), 41943041u);
  EXPECT_EQ(random.Next(), 58720359u);
  EXPECT_EQ(random.Next(), 3588806011781223u);
  EXPECT_EQ(random.Next(), 3591011842654386u);
}

// A change of this hash changes every recorded simulation.
TEST(Random, MatchesGoldenSequence) {
  Random random(1, 2, 3);
  Fnv1a hash;
  for (int i = 0; i < 10'000; ++i) {
    hash.Add(random.Uniform());
    hash.Add(random.Normal());
    hash.Add(random.Exponential(5));
    hash.Add(random.Index(1000));
  }
  EXPECT_EQ(hash.value(), 0x56046d1b8dcde8d4u);
}

TEST(Random, StreamsDiffer) {
  std::set<std::uint64_t> first_numbers;
  for (std::uint32_t seed = 0; seed < 20; ++seed) {
    for (std::uint32_t component = 0; component < 20; ++component) {
      for (std::uint32_t purpose = 0; purpose < 20; ++purpose) {
        first_numbers.insert(Random(seed, component, purpose).Next());
      }
    }
  }
  EXPECT_EQ(first_numbers.size(), 8000u);
}

TEST(Random, EveryDrawTakesOneNumber) {
  ForEachSeed(20, [](std::uint64_t seed) {
    Random draws(seed, 0, 0);
    Random numbers(seed, 0, 0);
    draws.Uniform();
    draws.Normal();
    draws.Exponential(1);
    draws.Index(7);
    for (int i = 0; i < 4; ++i) numbers.Next();
    EXPECT_EQ(draws.Next(), numbers.Next());
  });
}

TEST(Random, DrawsHaveTheRightDistribution) {
  constexpr int kCount = 200'000;
  Random random(1, 0, 0);
  double uniform = 0;
  double normal = 0;
  double normal_squared = 0;
  double exponential = 0;
  std::array<int, 6> index{};
  for (int i = 0; i < kCount; ++i) {
    const double u = random.Uniform();
    ASSERT_GT(u, 0);
    ASSERT_LT(u, 1);
    uniform += u;
    const double z = random.Normal();
    normal += z;
    normal_squared += z * z;
    exponential += random.Exponential(3);
    ++index.at(static_cast<std::size_t>(random.Index(6)));
  }
  // Each limit is about five standard errors.
  EXPECT_NEAR(uniform / kCount, 0.5, 0.0035);
  EXPECT_NEAR(normal / kCount, 0, 0.0115);
  EXPECT_NEAR(normal_squared / kCount, 1, 0.016);
  EXPECT_NEAR(exponential / kCount, 3, 0.034);
  for (const int count : index) EXPECT_NEAR(count, kCount / 6.0, 850);
}

}  // namespace
}  // namespace strikeline
