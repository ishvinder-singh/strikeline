#ifndef STRIKELINE_TESTS_PROTOCOL_DESCRIBE_H_
#define STRIKELINE_TESTS_PROTOCOL_DESCRIBE_H_

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "protocol/feed_messages.h"

namespace strikeline {

// Messages as text, for expectations and for the comparison with the Python
// decoder: the name of the message, then its fields as name=value. Reserved
// fields are left out.

enum class HeaderText : std::uint8_t { kLeaveOut, kInclude };

// One order entry message of a valid length. A mass quote gives one more line
// for each entry.
std::string DescribeMessage(std::span<const std::byte> message,
                            HeaderText header = HeaderText::kLeaveOut);

std::string DescribePacketHeader(std::span<const std::byte> packet);

// The messages of a valid packet, without size and type.
std::vector<std::string> DescribePacket(std::span<const std::byte> packet);

std::string Describe(const OrderAdd& message);
std::string Describe(const OrderDelete& message);
std::string Describe(const OrderReduce& message);
std::string Describe(const OrderExecute& message);
std::string Describe(const SnapshotBegin& message);
std::string Describe(const SnapshotEnd& message);

}  // namespace strikeline

#endif  // STRIKELINE_TESTS_PROTOCOL_DESCRIBE_H_
