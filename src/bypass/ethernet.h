#ifndef STRIKELINE_BYPASS_ETHERNET_H_
#define STRIKELINE_BYPASS_ETHERNET_H_

#include <cstddef>
#include <cstdint>
#include <span>

namespace strikeline {

enum class FrameStatus : std::uint8_t {
  kGood,
  // Not a whole UDP packet over IPv4, or one with IP options.
  kMalformed,
  kBadChecksum,
};

struct UdpFrame {
  FrameStatus status = FrameStatus::kMalformed;
  // Only of a good frame:
  std::uint16_t port = 0;  // where it goes
  std::span<const std::byte> payload;
};

// Finds the UDP packet in an Ethernet frame. Checks the lengths and checksums
// like the kernel, but not the addresses. Accepts any bytes.
[[nodiscard]] UdpFrame ReadUdpFrame(std::span<const std::byte> frame);

}  // namespace strikeline

#endif  // STRIKELINE_BYPASS_ETHERNET_H_
