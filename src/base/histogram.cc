#include "base/histogram.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>

#include "base/check.h"

namespace strikeline {

std::size_t Histogram::BucketOf(std::int64_t value) {
  const auto bits = static_cast<std::uint64_t>(value);
  if (bits < kBucketsPerPower) return static_cast<std::size_t>(bits);
  // The value is (128 + position) * 2^shift, plus a rest that the bucket drops.
  const int shift = std::bit_width(bits) - kBits - 1;
  const auto position =
      static_cast<std::size_t>((bits >> shift) - kBucketsPerPower);
  return (static_cast<std::size_t>(shift) + 1) * kBucketsPerPower + position;
}

std::int64_t Histogram::MiddleOf(std::size_t bucket) {
  if (bucket < 2 * kBucketsPerPower) return static_cast<std::int64_t>(bucket);
  const std::size_t shift = bucket / kBucketsPerPower - 1;
  const std::uint64_t lowest =
      std::uint64_t{kBucketsPerPower + bucket % kBucketsPerPower} << shift;
  return static_cast<std::int64_t>(lowest + (std::uint64_t{1} << (shift - 1)));
}

void Histogram::Record(std::int64_t value) {
  SL_DCHECK(value >= 0);
  ++counts_[BucketOf(value)];
  ++count_;
  max_ = std::max(max_, value);
}

std::int64_t Histogram::Percentile(double percent) const {
  if (count_ == 0) return 0;
  const auto wanted = static_cast<std::int64_t>(
      std::ceil(percent / 100 * static_cast<double>(count_)));
  std::int64_t seen = 0;
  for (std::size_t bucket = 0; bucket < counts_.size(); ++bucket) {
    seen += counts_[bucket];
    if (seen >= std::max<std::int64_t>(wanted, 1))
      return std::min(MiddleOf(bucket), max_);
  }
  return max_;
}

}  // namespace strikeline
