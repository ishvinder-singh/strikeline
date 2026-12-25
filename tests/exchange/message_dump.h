#ifndef STRIKELINE_TESTS_EXCHANGE_MESSAGE_DUMP_H_
#define STRIKELINE_TESTS_EXCHANGE_MESSAGE_DUMP_H_

#include <cstddef>
#include <span>

namespace strikeline {

// If SL_MESSAGE_DUMP names a directory, these append each message to
// messages.bin in it, and what the C++ decoder reads from it to messages.txt.
// scripts/decode_protocol.py compares the two.
void DumpPacket(std::span<const std::byte> packet);
void DumpOrderMessage(std::span<const std::byte> message);

}  // namespace strikeline

#endif  // STRIKELINE_TESTS_EXCHANGE_MESSAGE_DUMP_H_
