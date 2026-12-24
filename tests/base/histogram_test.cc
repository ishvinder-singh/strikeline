#include "base/histogram.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>

#include "base/random.h"
#include "gtest/gtest.h"
#include "tests/seeds.h"

namespace strikeline {
namespace {

TEST(Histogram, MatchesSortedSamples) {
  ForEachSeed(50, [](std::uint64_t seed) {
    Random random(seed, 0, 0);
    Histogram histogram;
    std::vector<std::int64_t> samples(
        1 + static_cast<std::size_t>(random.Index(5000)));
    const double mean = std::pow(10, 9 * random.Uniform());
    for (std::int64_t& sample : samples) {
      sample = static_cast<std::int64_t>(random.Exponential(mean));
      histogram.Record(sample);
    }
    std::ranges::sort(samples);
    for (const double percent : {0.0, 1.0, 50.0, 90.0, 99.0, 99.9, 100.0}) {
      const double rank =
          std::ceil(percent / 100 * static_cast<double>(samples.size()));
      const auto exact = static_cast<double>(
          samples[static_cast<std::size_t>(std::max(rank, 1.0)) - 1]);
      EXPECT_NEAR(static_cast<double>(histogram.Percentile(percent)), exact,
                  0.004 * exact)
          << percent;
    }
    EXPECT_EQ(histogram.count(), static_cast<std::int64_t>(samples.size()));
    EXPECT_EQ(histogram.max(), samples.back());
  });
}

TEST(Histogram, HandlesTheEndsOfTheRange) {
  Histogram histogram;
  EXPECT_EQ(histogram.Percentile(50), 0);
  constexpr std::int64_t kLargest = std::numeric_limits<std::int64_t>::max();
  histogram.Record(0);
  histogram.Record(kLargest);
  EXPECT_EQ(histogram.Percentile(50), 0);
  EXPECT_NEAR(static_cast<double>(histogram.Percentile(100)) /
                  static_cast<double>(kLargest),
              1, 0.004);
}

}  // namespace
}  // namespace strikeline
