#include "bypass/ethernet.h"

#include <gtest/gtest.h>

#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace strikeline {
namespace {

// What Linux 7.0 sent for "strikeline!" from 10.77.0.1:40000 to
// 239.255.0.1:21000. The payload has an odd length.
constexpr std::string_view kFrame =
    "01005e7f0001ae4e1dfb8bc80800"
    "450000276d824000011111f60a4d0001efff0001"
    "9c4052080013ca1e"
    "737472696b656c696e6521";
constexpr std::size_t kIp = 14;
constexpr std::size_t kUdp = kIp + 20;
constexpr std::size_t kPayload = kUdp + 8;

std::vector<std::byte> Bytes(std::string_view hex) {
  std::vector<std::byte> bytes;
  for (std::size_t i = 0; i < hex.size(); i += 2) {
    bytes.push_back(static_cast<std::byte>(
        std::stoi(std::string(hex.substr(i, 2)), nullptr, 16)));
  }
  return bytes;
}

std::string Text(std::span<const std::byte> bytes) {
  std::string text;
  for (const std::byte byte : bytes) text += std::to_integer<char>(byte);
  return text;
}

// `value` takes two bytes.
void Set(std::vector<std::byte>& frame, std::size_t place, unsigned value) {
  frame[place] = static_cast<std::byte>(value >> 8U);
  frame[place + 1] = static_cast<std::byte>(value);
}

// The checksum as RFC 791 defines it, one number after the other.
void SetIpChecksum(std::vector<std::byte>& frame) {
  Set(frame, kIp + 10, 0);
  unsigned sum = 0;
  for (std::size_t i = kIp; i < kUdp; i += 2) {
    sum += std::to_integer<unsigned>(frame[i]) << 8U |
           std::to_integer<unsigned>(frame[i + 1]);
  }
  while (sum > 0xffff) sum = (sum & 0xffffU) + (sum >> 16U);
  Set(frame, kIp + 10, ~sum & 0xffffU);
}

FrameStatus StatusOf(const std::vector<std::byte>& frame) {
  return ReadUdpFrame(frame).status;
}

TEST(Ethernet, ReadsWhatLinuxSends) {
  const auto bytes = Bytes(kFrame);
  const UdpFrame frame = ReadUdpFrame(bytes);
  EXPECT_EQ(frame.status, FrameStatus::kGood);
  EXPECT_EQ(frame.port, 21000);
  EXPECT_EQ(Text(frame.payload), "strikeline!");

  const auto even = Bytes(
      "01005e7f0001ae4e1dfb8bc80800450000266d814000011111f80a4d0001efff0001"
      "9c4052080012eb20737472696b656c696e65");
  EXPECT_EQ(Text(ReadUdpFrame(even).payload), "strikeline");
  const auto empty = Bytes(
      "01005e7f0001ae4e1dfb8bc808004500001c6d7f4000011112040a4d0001efff0001"
      "9c40520800081747");
  EXPECT_EQ(StatusOf(empty), FrameStatus::kGood);
  EXPECT_TRUE(ReadUdpFrame(empty).payload.empty());
}

// Network cards send at least 60 bytes.
TEST(Ethernet, IgnoresPadding) {
  auto bytes = Bytes(kFrame);
  bytes.resize(60, std::byte{0xaa});
  EXPECT_EQ(Text(ReadUdpFrame(bytes).payload), "strikeline!");
}

TEST(Ethernet, RejectsBadChecksums) {
  // The same packet as Linux gives it to a card that calculates the checksum
  // itself, or to a virtual cable that does not.
  const auto unfinished = Bytes(
      "01005e7f0001ae4e1dfb8bc80800450000276d644000011112140a4d0001efff0001"
      "9c4052080013fa72737472696b656c696e6521");
  EXPECT_EQ(StatusOf(unfinished), FrameStatus::kBadChecksum);

  // Any bit from the start of the IP header to the end of the payload.
  const auto good = Bytes(kFrame);
  for (std::size_t bit = kIp * 8; bit < good.size() * 8; ++bit) {
    auto bytes = good;
    bytes[bit / 8] ^= std::byte{1} << (bit % 8);
    EXPECT_NE(StatusOf(bytes), FrameStatus::kGood) << "bit " << bit;
  }

  auto unused = good;
  Set(unused, kUdp + 6, 0);
  EXPECT_EQ(StatusOf(unused), FrameStatus::kGood);
  unused[kPayload] ^= std::byte{1};
  EXPECT_EQ(StatusOf(unused), FrameStatus::kGood);
}

TEST(Ethernet, RejectsWhatIsNotAPlainUdpPacket) {
  const auto status_with = [](std::size_t place, unsigned value) {
    auto bytes = Bytes(kFrame);
    Set(bytes, place, value);
    SetIpChecksum(bytes);
    // So that no wrong checksum hides the reason.
    Set(bytes, kUdp + 6, 0);
    return StatusOf(bytes);
  };
  EXPECT_EQ(status_with(kIp + 4, 1), FrameStatus::kGood);        // its number
  EXPECT_EQ(status_with(12, 0x86dd), FrameStatus::kMalformed);   // IPv6
  EXPECT_EQ(status_with(kIp, 0x4600), FrameStatus::kMalformed);  // options
  EXPECT_EQ(status_with(kIp, 0x6500), FrameStatus::kMalformed);  // version 6
  EXPECT_EQ(status_with(kIp + 6, 0x4000), FrameStatus::kGood);
  EXPECT_EQ(status_with(kIp + 6, 0x2000), FrameStatus::kMalformed);  // first
  EXPECT_EQ(status_with(kIp + 6, 0x0001), FrameStatus::kMalformed);  // last
  EXPECT_EQ(status_with(kIp + 8, 0x0106), FrameStatus::kMalformed);  // TCP
}

TEST(Ethernet, ChecksAllLengths) {
  const auto good = Bytes(kFrame);
  for (std::size_t size = 0; size < good.size(); ++size) {
    // Of exactly this size, so that a sanitizer notices a read past the end.
    const std::vector<std::byte> part(
        good.begin(), good.begin() + static_cast<std::ptrdiff_t>(size));
    EXPECT_EQ(StatusOf(part), FrameStatus::kMalformed) << size;
  }

  // The number of bytes in the payload, or nothing for a malformed packet.
  const auto payload_with = [&](unsigned ip_length,
                                unsigned udp_length) -> std::optional<int> {
    auto bytes = good;
    Set(bytes, kIp + 2, ip_length);
    SetIpChecksum(bytes);
    Set(bytes, kUdp + 4, udp_length);
    Set(bytes, kUdp + 6, 0);
    const UdpFrame frame = ReadUdpFrame(bytes);
    if (frame.status == FrameStatus::kMalformed) return std::nullopt;
    return static_cast<int>(frame.payload.size());
  };
  // The frame holds an IP packet of 39 bytes, 19 of them UDP.
  EXPECT_EQ(payload_with(39, 19), 11);
  EXPECT_EQ(payload_with(40, 19), std::nullopt);
  EXPECT_EQ(payload_with(39, 20), std::nullopt);
  EXPECT_EQ(payload_with(38, 19), std::nullopt);
  EXPECT_EQ(payload_with(39, 18), 10);
  EXPECT_EQ(payload_with(39, 8), 0);
  EXPECT_EQ(payload_with(39, 7), std::nullopt);
  EXPECT_EQ(payload_with(28, 8), 0);
  EXPECT_EQ(payload_with(27, 8), std::nullopt);
  EXPECT_EQ(payload_with(19, 8), std::nullopt);
  EXPECT_EQ(payload_with(0, 8), std::nullopt);
}

}  // namespace
}  // namespace strikeline
