#ifndef STRIKELINE_LIVE_WIRE_LOG_H_
#define STRIKELINE_LIVE_WIRE_LOG_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include "base/ring.h"
#include "base/time.h"
#include "protocol/feed_messages.h"

namespace strikeline {

// A wire log holds everything that a market maker's hot path was given, and
// everything that it sent. Fed with the same input, another hot path must send
// the same bytes.
//
// The file begins like a journal, with the magic below. Entries follow, each
// made of a header, its bytes, and zeros up to a multiple of the size of a
// cell.
inline constexpr std::string_view kWireLogMagic = "SLWIRE01";

enum class WireKind : std::uint8_t {
  // Input
  kStart = 1,  // the hot path was made
  kFeedPacket = 2,
  kOrderBytes = 3,
  kTimer = 4,
  kConnected = 5,
  kDisconnected = 6,
  kSurface = 7,  // the one of the configuration
  kKill = 8,
  // Output
  kMessageSent = 9,
  kConnectionClosed = 10,
};

struct WireHeader {
  TimeNs time = 0;
  // Counts all entries, also those that found no room in the ring. So a hole in
  // the numbers shows that the log is incomplete.
  std::uint32_t number = 0;
  std::uint16_t size = 0;  // of the bytes that follow
  WireKind kind{};
  FeedStream stream{};  // of a packet
};
static_assert(sizeof(WireHeader) == 16);

struct WireCell {
  std::array<std::byte, 64> bytes;
};

// Writes entries into a ring, from which another thread takes them.
class WireLog {
 public:
  explicit WireLog(Ring<WireCell>& ring);

  // At most 65,535 bytes.
  void Write(TimeNs now, WireKind kind, std::span<const std::byte> bytes = {},
             FeedStream stream = {});
  // Entries for which there was no room.
  [[nodiscard]] std::uint64_t dropped() const { return dropped_; }

 private:
  Ring<WireCell>& ring_;
  std::vector<WireCell> entry_;  // working memory
  std::uint32_t number_ = 0;
  std::uint64_t dropped_ = 0;
};

// Reads the entries of a log, for as long as its bytes live.
class WireLogReader {
 public:
  explicit WireLogReader(std::span<const std::byte> entries) : rest_(entries) {}

  struct Entry {
    WireHeader header;
    std::span<const std::byte> bytes;
  };
  // Nothing at the end. A file that ends within an entry is good: the entry is
  // left out.
  std::optional<Entry> Next();

 private:
  std::span<const std::byte> rest_;
};

}  // namespace strikeline

#endif  // STRIKELINE_LIVE_WIRE_LOG_H_
