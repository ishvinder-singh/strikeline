#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "base/check.h"
#include "bypass/ethernet.h"

namespace strikeline {
namespace {

constexpr std::size_t kIp = 14;
constexpr std::size_t kUdp = kIp + 20;
constexpr std::size_t kPayload = kUdp + 8;

unsigned Number(std::span<const std::byte> bytes, std::size_t place) {
  return std::to_integer<unsigned>(bytes[place]) << 8U |
         std::to_integer<unsigned>(bytes[place + 1]);
}

// The checksum as RFC 1071 defines it, one number after the other.
unsigned Checksum(std::span<const std::byte> bytes, unsigned sum) {
  for (std::size_t i = 0; i < bytes.size(); ++i)
    sum += std::to_integer<unsigned>(bytes[i]) << (i % 2 == 0 ? 8U : 0U);
  while (sum > 0xffff) sum = (sum & 0xffffU) + (sum >> 16U);
  return ~sum & 0xffffU;
}

void Set(std::span<std::byte> bytes, std::size_t place, unsigned value) {
  bytes[place] = static_cast<std::byte>(value >> 8U);
  bytes[place + 1] = static_cast<std::byte>(value);
}

// Random bytes would never have the right checksums.
void Repair(std::span<std::byte> frame) {
  const auto ip = frame.subspan(kIp);
  Set(ip, 10, 0);
  Set(ip, 10, Checksum(ip.first(20), 0));
  const auto udp = frame.subspan(kUdp);
  const std::size_t length = std::min<std::size_t>(Number(udp, 4), udp.size());
  if (length < 8) return;
  Set(udp, 6, 0);
  const unsigned addresses =
      Number(ip, 12) + Number(ip, 14) + Number(ip, 16) + Number(ip, 18);
  const unsigned sum =
      Checksum(udp.first(length), addresses + 17 + Number(udp, 4));
  Set(udp, 6, sum == 0 ? 0xffff : sum);
}

}  // namespace
}  // namespace strikeline

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data,
                                      std::size_t size);

// Any bytes are refused or give a payload within the frame, and a good packet
// with a checksum is refused after one bit has changed. The input is a control
// byte, the place of this bit in two bytes, and the frame.
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data,
                                      std::size_t size) {
  using namespace strikeline;  // NOLINT(google-build-using-namespace)
  if (size < 3) return 0;
  const auto input = std::as_bytes(std::span(data, size));
  // Of exactly this size, so that a read past the end is an error.
  std::vector<std::byte> frame(input.begin() + 3, input.end());
  const bool is_repaired =
      (input[0] & std::byte{1}) != std::byte{0} && frame.size() >= kPayload;
  if (is_repaired) Repair(frame);

  const UdpFrame packet = ReadUdpFrame(frame);
  if (packet.status != FrameStatus::kGood) return 0;
  const std::size_t length = Number(frame, kUdp + 4);
  SL_CHECK(packet.payload.data() == frame.data() + kPayload);
  SL_CHECK(packet.payload.size() == length - 8);
  SL_CHECK(kUdp + length <= frame.size());
  SL_CHECK(packet.port == Number(frame, kUdp + 2));

  const bool has_checksum = Number(frame, kUdp + 6) != 0;
  const std::size_t bit = Number(input, 1) % ((kUdp + length - kIp) * 8);
  frame[kIp + bit / 8] ^= std::byte{1} << (bit % 8);
  const bool still_has_one = Number(frame, kUdp + 6) != 0;
  if (has_checksum && still_has_one)
    SL_CHECK(ReadUdpFrame(frame).status != FrameStatus::kGood);
  return 0;
}
