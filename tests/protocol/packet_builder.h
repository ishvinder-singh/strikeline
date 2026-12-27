#ifndef STRIKELINE_TESTS_PROTOCOL_PACKET_BUILDER_H_
#define STRIKELINE_TESTS_PROTOCOL_PACKET_BUILDER_H_

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <vector>

#include "protocol/feed_messages.h"
#include "protocol/order_messages.h"

namespace strikeline {

template <class T>
void AppendBytes(std::vector<std::byte>& target, const T& value) {
  // GCC 14 warns wrongly about insert() into an empty vector.
  const std::size_t end = target.size();
  target.resize(end + sizeof(value));
  std::memcpy(target.data() + end, &value, sizeof(value));
}

// A packet with the right length and count for its messages.
template <class... Messages>
std::vector<std::byte> MakePacket(PacketHeader header,
                                  const Messages&... messages) {
  header.length = static_cast<std::uint16_t>(sizeof(PacketHeader) +
                                             (sizeof(Messages) + ... + 0));
  header.msg_count = sizeof...(messages);
  std::vector<std::byte> packet;
  AppendBytes(packet, header);
  (AppendBytes(packet, messages), ...);
  return packet;
}

inline std::vector<std::byte> MakeMassQuote(
    std::uint32_t seq, std::uint64_t send_time_ns,
    std::span<const QuoteEntry> entries) {
  std::vector<std::byte> bytes;
  AppendBytes(bytes, MassQuote{.header = HeaderFor<MassQuote>(
                                   seq, send_time_ns,
                                   sizeof(MassQuote) + entries.size_bytes()),
                               .entry_count =
                                   static_cast<std::uint8_t>(entries.size())});
  for (const QuoteEntry& entry : entries) AppendBytes(bytes, entry);
  return bytes;
}

}  // namespace strikeline

#endif  // STRIKELINE_TESTS_PROTOCOL_PACKET_BUILDER_H_
