#ifndef STRIKELINE_BASE_RANDOM_H_
#define STRIKELINE_BASE_RANDOM_H_

#include <array>
#include <cstdint>

namespace strikeline {

// A sequence of random numbers that is the same on every platform, unlike the
// distributions of the standard library. Generator: xoshiro256++ by Blackman
// and Vigna. Every draw below takes exactly one number from it, so a change in
// how one draw is used never shifts the draws that follow.
class Random {
 public:
  // Streams with different components or purposes are independent of each
  // other.
  Random(std::uint64_t seed, std::uint32_t component, std::uint32_t purpose);

  explicit Random(const std::array<std::uint64_t, 4>& state) : state_(state) {}

  std::uint64_t Next();

  // In the open interval (0, 1).
  double Uniform();
  double Normal();
  double Exponential(double mean);
  // One of 0, 1, ..., count - 1.
  std::int64_t Index(std::int64_t count);

 private:
  std::array<std::uint64_t, 4> state_;
};

// Steele, Lea and Flood's SplitMix64: advances `state` and returns the next
// number.
std::uint64_t SplitMix64(std::uint64_t& state);

}  // namespace strikeline

#endif  // STRIKELINE_BASE_RANDOM_H_
