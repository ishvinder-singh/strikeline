#include "bypass/ethernet.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "protocol/wire.h"

namespace strikeline {
namespace {

constexpr std::size_t kEthernetHeader = 14;
constexpr std::size_t kIpHeader = 20;  // without options
constexpr std::size_t kUdpHeader = 8;

// Networks send the higher byte first.
std::uint16_t Number(std::span<const std::byte> bytes, std::size_t place) {
  return static_cast<std::uint16_t>(
      std::to_integer<unsigned>(bytes[place]) << 8U |
      std::to_integer<unsigned>(bytes[place + 1]));
}

// Adds up the bytes as numbers of 16 bits, with a zero byte at the end if one
// is missing. Internet checksums need this sum only modulo 65,535. So 32 bits
// can be added at once, and the order of the bytes in a number does not matter.
std::uint64_t Sum(std::span<const std::byte> bytes) {
  std::uint64_t sum = 0;
  for (; bytes.size() >= sizeof(std::uint32_t);
       bytes = bytes.subspan(sizeof(std::uint32_t))) {
    sum += Load<std::uint32_t>(bytes);
  }
  std::array<std::byte, sizeof(std::uint32_t)> rest{};
  std::ranges::copy(bytes, rest.begin());
  return sum + Load<std::uint32_t>(rest);
}

// `sum` includes the checksum, which was chosen to make this true.
bool IsRight(std::uint64_t sum) { return sum % 0xffff == 0; }

}  // namespace

UdpFrame ReadUdpFrame(std::span<const std::byte> frame) {
  constexpr UdpFrame kMalformed{
      .status = FrameStatus::kMalformed, .port = 0, .payload = {}};
  constexpr UdpFrame kBadChecksum{
      .status = FrameStatus::kBadChecksum, .port = 0, .payload = {}};
  if (frame.size() < kEthernetHeader + kIpHeader + kUdpHeader)
    return kMalformed;
  constexpr std::uint16_t kIpv4 = 0x0800;
  if (Number(frame, 12) != kIpv4) return kMalformed;

  const auto ip = frame.subspan(kEthernetHeader);
  constexpr std::byte kVersionAndLength{0x45};  // 4, and 5 words of 32 bits
  constexpr std::uint16_t kFragmentBits = 0x3fff;
  constexpr std::byte kUdp{17};
  const std::size_t ip_length = Number(ip, 2);
  if (ip[0] != kVersionAndLength || (Number(ip, 6) & kFragmentBits) != 0 ||
      ip[9] != kUdp || ip_length < kIpHeader + kUdpHeader ||
      ip_length > ip.size()) {
    return kMalformed;
  }
  if (!IsRight(Sum(ip.first(kIpHeader)))) return kBadChecksum;

  // A short frame has padding after the packet.
  const auto udp = ip.first(ip_length).subspan(kIpHeader);
  const std::size_t udp_length = Number(udp, 4);
  if (udp_length < kUdpHeader || udp_length > udp.size()) return kMalformed;
  const bool has_checksum = Number(udp, 6) != 0;
  if (has_checksum) {
    // It also covers the addresses, the protocol and the length.
    const std::array protocol = {std::byte{0}, kUdp};
    const std::uint64_t sum = Sum(ip.subspan(12, 8)) + Sum(protocol) +
                              Sum(udp.subspan(4, 2)) +
                              Sum(udp.first(udp_length));
    if (!IsRight(sum)) return kBadChecksum;
  }
  return {.status = FrameStatus::kGood,
          .port = Number(udp, 2),
          .payload = udp.first(udp_length).subspan(kUdpHeader)};
}

}  // namespace strikeline
