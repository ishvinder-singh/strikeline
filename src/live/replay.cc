#include "live/replay.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <deque>
#include <optional>
#include <span>
#include <string>
#include <type_traits>
#include <vector>

#include "base/time.h"
#include "journal/records.h"
#include "live/wire_log.h"
#include "maker/fit_path.h"
#include "maker/hot_path.h"
#include "maker/maker_config.h"
#include "maker/path_messages.h"
#include "pricing/contracts.h"
#include "protocol/feed_messages.h"

namespace strikeline {
namespace {

// A struct as it lay in memory. Nothing if the size is wrong.
template <class T>
std::optional<T> Read(std::span<const std::byte> bytes) {
  static_assert(std::is_trivially_copyable_v<T>);
  T value;
  if (bytes.size() != sizeof(value)) return std::nullopt;
  std::memcpy(&value, bytes.data(), sizeof(value));
  return value;
}

struct Output {
  TimeNs time = 0;
  WireKind kind{};
  std::vector<std::byte> bytes;
};

// Keeps what the path does until the log has confirmed it.
class ReplaySink {
 public:
  void SetTime(TimeNs now) { now_ = now; }
  void Send(std::span<const std::byte> message) {
    outputs_.push_back({.time = now_,
                        .kind = WireKind::kMessageSent,
                        .bytes = {message.begin(), message.end()}});
  }
  static void SendNow() {}
  void CloseConnection() {
    outputs_.push_back(
        {.time = now_, .kind = WireKind::kConnectionClosed, .bytes = {}});
  }
  // It does not matter for the messages whether the fit path has room.
  static bool SendOwnOrders(const OwnOrders& /*orders*/) { return true; }
  static void LoseOwnOrders() {}
  void SendSurface(const SurfaceUpdate& update) {
    const auto bytes = std::as_bytes(std::span(&update, 1));
    outputs_.push_back({.time = now_,
                        .kind = WireKind::kSurfaceSent,
                        .bytes = {bytes.begin(), bytes.end()}});
  }
  void Journal(const Record& /*record*/) {}

  [[nodiscard]] bool empty() const { return outputs_.empty(); }
  // Whether `entry` is what the path did first. Then forgets it.
  bool Confirm(const WireLogReader::Entry& entry) {
    if (outputs_.empty()) return false;
    const Output output = outputs_.front();
    outputs_.pop_front();
    if (output.time != entry.header.time || output.kind != entry.header.kind)
      return false;
    if (output.kind != WireKind::kSurfaceSent)
      return std::ranges::equal(output.bytes, entry.bytes);
    // It has bytes between its members that mean nothing.
    const auto sent = Read<SurfaceUpdate>(output.bytes);
    const auto logged = Read<SurfaceUpdate>(entry.bytes);
    return logged == sent;
  }

 private:
  TimeNs now_ = 0;
  std::deque<Output> outputs_;
};

bool IsOutput(WireKind kind) {
  return kind == WireKind::kMessageSent ||
         kind == WireKind::kConnectionClosed || kind == WireKind::kSurfaceSent;
}

// Returns false for an entry that no log can have.
bool Give(const WireLogReader::Entry& entry, HotPath& hot_path,
          ReplaySink& sink) {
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
    case WireKind::kSurface: {
      const auto update = Read<SurfaceUpdate>(entry.bytes);
      if (!update) return false;
      hot_path.OnSurface(now, *update, sink);
      return true;
    }
    case WireKind::kKill:
      hot_path.OnKill(now, sink);
      return true;
    default:
      return false;
  }
}

bool Give(const WireLogReader::Entry& entry, FitPath& fit_path,
          ReplaySink& sink) {
  const TimeNs now = entry.header.time;
  switch (entry.header.kind) {
    case WireKind::kFeedPacket:
      if (entry.header.stream > FeedStream::kSnapshot) return false;
      fit_path.OnFeedPacket(now, entry.header.stream, entry.bytes, sink);
      return true;
    case WireKind::kTimer:
      fit_path.OnTimer(now, sink);
      return true;
    case WireKind::kOwnOrders: {
      const auto orders = Read<OwnOrders>(entry.bytes);
      if (!orders) return false;
      fit_path.OnOwnOrders(*orders);
      return true;
    }
    case WireKind::kOwnOrdersMissing:
      fit_path.SetOwnOrdersMissing(now, true);
      return true;
    case WireKind::kOwnOrdersComplete:
      fit_path.SetOwnOrdersMissing(now, false);
      return true;
    default:
      return false;
  }
}

template <class Path>
ReplayResult Replay(std::span<const std::byte> entries,
                    const MakerConfig& config, const ExchangeRules& rules,
                    const Contracts& contracts) {
  ReplayResult result;
  WireLogReader log(entries);
  std::optional<Path> path;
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
      path.emplace(config, rules, contracts, now);
    } else if (IsOutput(header.kind)) {
      if (!sink.Confirm(*entry)) return fail("the new path sends another one");
      if (header.kind != WireKind::kConnectionClosed) ++result.messages;
    } else {
      if (!sink.empty()) return fail("the new path sends more before it");
      sink.SetTime(now);
      if (!Give(*entry, *path, sink))
        return fail("no market maker writes such an entry");
      ++result.events;
    }
  }
  // A process that was killed may not have written its last messages, so what
  // the sink still holds is no error.
  return result;
}

}  // namespace

ReplayResult ReplayHotPath(std::span<const std::byte> entries,
                           const MakerConfig& config,
                           const ExchangeRules& rules,
                           const Contracts& contracts) {
  return Replay<HotPath>(entries, config, rules, contracts);
}

ReplayResult ReplayFitPath(std::span<const std::byte> entries,
                           const MakerConfig& config,
                           const ExchangeRules& rules,
                           const Contracts& contracts) {
  return Replay<FitPath>(entries, config, rules, contracts);
}

}  // namespace strikeline
