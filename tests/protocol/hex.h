#ifndef STRIKELINE_TESTS_PROTOCOL_HEX_H_
#define STRIKELINE_TESTS_PROTOCOL_HEX_H_

#include <cstddef>
#include <span>
#include <string>
#include <string_view>

namespace strikeline {

// Bytes as hexadecimal digits, with a space after every 8 bytes.
inline std::string Hex(std::span<const std::byte> bytes) {
  static constexpr std::string_view kDigits = "0123456789abcdef";
  std::string text;
  for (std::size_t i = 0; i < bytes.size(); ++i) {
    if (i > 0 && i % 8 == 0) text += ' ';
    const auto value = std::to_integer<unsigned>(bytes[i]);
    text += kDigits[value >> 4];
    text += kDigits[value & 0xf];
  }
  return text;
}

}  // namespace strikeline

#endif  // STRIKELINE_TESTS_PROTOCOL_HEX_H_
