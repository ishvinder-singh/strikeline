#include "live/wire_log.h"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <optional>
#include <span>

#include "base/check.h"
#include "base/ring.h"
#include "base/time.h"
#include "protocol/feed_messages.h"

namespace strikeline {
namespace {

constexpr std::size_t kMaxBytes = std::numeric_limits<std::uint16_t>::max();

constexpr std::size_t CellsFor(std::size_t bytes) {
  return (sizeof(WireHeader) + bytes + sizeof(WireCell) - 1) / sizeof(WireCell);
}

}  // namespace

WireLog::WireLog(Ring<WireCell>& ring)
    : ring_(ring), entry_(CellsFor(kMaxBytes)) {}

void WireLog::Write(TimeNs now, WireKind kind, std::span<const std::byte> bytes,
                    FeedStream stream) {
  SL_CHECK(bytes.size() <= kMaxBytes);
  const WireHeader header{.time = now,
                          .number = ++number_,
                          .size = static_cast<std::uint16_t>(bytes.size()),
                          .kind = kind,
                          .stream = stream};
  const auto cells = std::span(entry_).first(CellsFor(bytes.size()));
  cells.back() = {};
  const auto target = std::as_writable_bytes(cells);
  std::memcpy(target.data(), &header, sizeof(header));
  if (!bytes.empty())
    std::memcpy(target.data() + sizeof(header), bytes.data(), bytes.size());
  if (!ring_.TryPush(cells)) ++dropped_;
}

std::optional<WireLogReader::Entry> WireLogReader::Next() {
  Entry entry;
  if (rest_.size() < sizeof(WireCell)) return std::nullopt;
  std::memcpy(&entry.header, rest_.data(), sizeof(WireHeader));
  const std::size_t size = CellsFor(entry.header.size) * sizeof(WireCell);
  if (rest_.size() < size) return std::nullopt;
  entry.bytes = rest_.subspan(sizeof(WireHeader), entry.header.size);
  rest_ = rest_.subspan(size);
  return entry;
}

}  // namespace strikeline
