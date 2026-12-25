#include "live/replay.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "base/time.h"
#include "journal/records.h"
#include "live/wire_log.h"
#include "maker/hot_path.h"
#include "maker/maker_config.h"
#include "pricing/contracts.h"
#include "pricing/vol_surface.h"
#include "protocol/feed_messages.h"

namespace strikeline {
namespace {

struct Output {
  TimeNs time = 0;
  WireKind kind{};
  std::vector<std::byte> bytes;
};

// Keeps what the hot path does until the log has confirmed it.
class ReplaySink {
 public:
  void SetTime(TimeNs now) { now_ = now; }
  void Send(std::span<const std::byte> message) {
    outputs_.push_back({.time = now_,
                        .kind = WireKind::kMessageSent,
                        .bytes = {message.begin(), message.end()}});
  }
  void CloseConnection() {
    outputs_.push_back(
        {.time = now_, .kind = WireKind::kConnectionClosed, .bytes = {}});
  }
  void Journal(const Record& /*record*/) {}

  [[nodiscard]] bool empty() const { return outputs_.empty(); }
  // Whether `entry` is what the hot path did first. Then forgets it.
  bool Confirm(const WireLogReader::Entry& entry) {
    if (outputs_.empty()) return false;
    const Output output = outputs_.front();
    outputs_.pop_front();
    return output.time == entry.header.time &&
           output.kind == entry.header.kind &&
           std::ranges::equal(output.bytes, entry.bytes);
  }

 private:
  TimeNs now_ = 0;
  std::deque<Output> outputs_;
};

bool IsOutput(WireKind kind) {
  return kind == WireKind::kMessageSent || kind == WireKind::kConnectionClosed;
}

// Returns false for an unknown kind or stream.
bool Give(const WireLogReader::Entry& entry, const VolSurface& surface,
          HotPath& hot_path, ReplaySink& sink) {
  const TimeNs now = entry.header.time;
  switch (entry.header.kind) {
    case WireKind::kFeedPacket:
      if (entry.header.stream > FeedStream::kSnapshot) return false;
      hot_path.OnFeedPacket(now, entry.header.stream, entry.bytes, sink);
      return true;
    case WireKind::kOrderBytes:
      hot_path.OnOrderBytes(now, entry.bytes, sink);
      return true;
    case WireKind::kTimer:
      hot_path.OnTimer(now, sink);
      return true;
    case WireKind::kConnected:
      hot_path.OnConnected(now, sink);
      return true;
    case WireKind::kDisconnected:
      hot_path.OnDisconnected(now, sink);
      return true;
    case WireKind::kSurface:
      hot_path.OnSurface(now, surface, sink);
      return true;
    case WireKind::kKill:
      hot_path.OnKill(now, sink);
      return true;
    default:
      return false;
  }
}

}  // namespace

ReplayResult Replay(std::span<const std::byte> entries,
                    const MakerConfig& config, const ExchangeRules& rules,
                    const Contracts& contracts, const VolSurface& surface) {
  ReplayResult result;
  WireLogReader log(entries);
  std::optional<HotPath> hot_path;
  ReplaySink sink;
  std::uint32_t number = 0;
  TimeNs now = 0;
  const auto fail = [&](const std::string& what) {
    result.error = "entry " + std::to_string(number) + " at " +
                   std::to_string(now) + " ns: " + what;
    return result;
  };
  while (const auto entry = log.Next()) {
    const WireHeader& header = entry->header;
    ++number;
    if (header.number != number) return fail("entries are missing before it");
    if (header.time < now) return fail("its time is before the last one");
    now = header.time;
    if ((number == 1) != (header.kind == WireKind::kStart))
      return fail("a log must begin with its only start");
    if (header.kind == WireKind::kStart) {
      hot_path.emplace(config, rules, contracts, now);
    } else if (IsOutput(header.kind)) {
      if (!sink.Confirm(*entry)) return fail("the hot path sends another one");
      if (header.kind == WireKind::kMessageSent) ++result.messages;
    } else {
      if (!sink.empty()) return fail("the hot path sends more before it");
      sink.SetTime(now);
      if (!Give(*entry, surface, *hot_path, sink))
        return fail("unknown kind or stream");
      ++result.events;
    }
  }
  // A process that was killed may not have written its last messages, so what
  // the sink still holds is no error.
  return result;
}

}  // namespace strikeline
