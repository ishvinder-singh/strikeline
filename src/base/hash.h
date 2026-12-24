#ifndef STRIKELINE_BASE_HASH_H_
#define STRIKELINE_BASE_HASH_H_

#include <bit>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <span>

namespace strikeline {

static_assert(std::endian::native == std::endian::little,
              "wire formats and hashes assume little-endian");

// FNV-1a with 64 bits: compares books and journals. It gives no protection
// against deliberate collisions.
class Fnv1a {
 public:
  constexpr void AddByte(std::uint8_t byte) {
    value_ = (value_ ^ byte) * 0x100000001b3;
  }

  constexpr void Add(std::span<const std::byte> bytes) {
    for (const std::byte byte : bytes)
      AddByte(std::to_integer<std::uint8_t>(byte));
  }

  // Adds the bytes of `number`, lowest first.
  constexpr void Add(std::integral auto number) {
    auto rest = static_cast<std::uint64_t>(number);
    for (std::size_t i = 0; i < sizeof(number); ++i, rest >>= 8)
      AddByte(static_cast<std::uint8_t>(rest & 0xff));
  }

  constexpr void Add(double number) {
    Add(std::bit_cast<std::uint64_t>(number));
  }

  [[nodiscard]] constexpr std::uint64_t value() const { return value_; }

 private:
  std::uint64_t value_ = 0xcbf29ce484222325;
};

}  // namespace strikeline

#endif  // STRIKELINE_BASE_HASH_H_
