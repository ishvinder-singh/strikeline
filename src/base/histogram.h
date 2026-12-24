#ifndef STRIKELINE_BASE_HISTOGRAM_H_
#define STRIKELINE_BASE_HISTOGRAM_H_

#include <array>
#include <cstddef>
#include <cstdint>

namespace strikeline {

// Counts latencies in fixed memory. Values below 128 are exact. Above, each
// power of two is split into 128 equal buckets, so a percentile is within 0.4%
// of the true value.
class Histogram {
 public:
  void Record(std::int64_t value);  // value >= 0

  // The smallest recorded value that at least `percent` of all values do not
  // exceed. 0 if nothing was recorded.
  [[nodiscard]] std::int64_t Percentile(double percent) const;

  [[nodiscard]] std::int64_t count() const { return count_; }
  [[nodiscard]] std::int64_t max() const { return max_; }

 private:
  static constexpr int kBits = 7;
  static constexpr std::size_t kBucketsPerPower = std::size_t{1} << kBits;

  static std::size_t BucketOf(std::int64_t value);
  static std::int64_t MiddleOf(std::size_t bucket);

  std::array<std::int64_t, kBucketsPerPower * (64 - kBits)> counts_{};
  std::int64_t count_ = 0;
  std::int64_t max_ = 0;
};

}  // namespace strikeline

#endif  // STRIKELINE_BASE_HISTOGRAM_H_
