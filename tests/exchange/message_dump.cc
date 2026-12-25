#include "tests/exchange/message_dump.h"

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <ios>
#include <span>
#include <string>

#include "protocol/wire.h"
#include "tests/protocol/describe.h"

namespace strikeline {
namespace {

struct Files {
  std::ofstream binary;
  std::ofstream text;
};

Files* OpenFiles() {
  // NOLINTNEXTLINE(concurrency-mt-unsafe): nothing changes the environment.
  const char* directory = std::getenv("SL_MESSAGE_DUMP");
  if (directory == nullptr) return nullptr;
  const std::string base = std::string(directory) + "/messages";
  static Files files{.binary = std::ofstream(base + ".bin", std::ios::binary),
                     .text = std::ofstream(base + ".txt")};
  return &files;
}

// Null if nothing is recorded.
Files* DumpFiles() {
  static Files* const kFiles = OpenFiles();
  return kFiles;
}

void Write(Files& files, std::uint8_t kind, std::span<const std::byte> bytes) {
  const auto length = static_cast<std::uint32_t>(bytes.size());
  for (const auto part : {AsBytes(kind), AsBytes(length), bytes}) {
    files.binary.write(reinterpret_cast<const char*>(part.data()),
                       std::ssize(part));
  }
}

}  // namespace

void DumpPacket(std::span<const std::byte> packet) {
  Files* const files = DumpFiles();
  if (files == nullptr) return;
  Write(*files, 0, packet);
  files->text << DescribePacketHeader(packet) << '\n';
  for (const std::string& line : DescribePacket(packet))
    files->text << line << '\n';
}

void DumpOrderMessage(std::span<const std::byte> message) {
  Files* const files = DumpFiles();
  if (files == nullptr) return;
  Write(*files, 1, message);
  files->text << DescribeMessage(message, HeaderText::kInclude) << '\n';
}

}  // namespace strikeline
