#include "base/random.h"

#include <bit>
#include <cstdint>

#include "base/check.h"
#include "base/math_functions.h"

namespace strikeline {

std::uint64_t SplitMix64(std::uint64_t& state) {
  state += 0x9e3779b97f4a7c15;
  std::uint64_t z = state;
  z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9;
  z = (z ^ (z >> 27)) * 0x94d049bb133111eb;
  return z ^ (z >> 31);
}

Random::Random(std::uint64_t seed, std::uint32_t component,
               std::uint32_t purpose)
    : state_{} {
  // Mixing the seed first keeps streams apart even if two seeds differ only in
  // the bits that hold the stream.
  std::uint64_t mixer =
      SplitMix64(seed) ^ ((std::uint64_t{component} << 32) | purpose);
  for (std::uint64_t& word : state_) word = SplitMix64(mixer);
}

std::uint64_t Random::Next() {
  auto& [a, b, c, d] = state_;
  const std::uint64_t result = std::rotl(a + d, 23) + a;
  const std::uint64_t shifted = b << 17;
  c ^= a;
  d ^= b;
  b ^= c;
  a ^= d;
  c ^= shifted;
  d = std::rotl(d, 45);
  return result;
}

double Random::Uniform() {
  // 52 random bits plus one half: never 0 and never 1.
  return (static_cast<double>(Next() >> 12) + 0.5) * 0x1p-52;
}

double Random::Normal() { return NormInv(Uniform()); }

double Random::Exponential(double mean) { return -mean * Log(Uniform()); }

std::int64_t Random::Index(std::int64_t count) {
  SL_DCHECK(count > 0 && count <= (std::int64_t{1} << 32));
  return static_cast<std::int64_t>(Uniform() * static_cast<double>(count));
}

}  // namespace strikeline
