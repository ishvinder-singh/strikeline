#include "view/live_merge.h"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <vector>

#include "base/time.h"
#include "base/types.h"
#include "journal/records.h"
#include "protocol/feed_messages.h"

namespace strikeline {
namespace {

// The number of the packet if this is the arrival of one that the world's
// journal names too.
std::optional<std::uint64_t> PacketOf(const Record& record) {
  if (record.type != RecordType::kPacketReceived) return std::nullopt;
  const auto packet = BodyOf<PacketReceived>(record);
  if (packet.channel != Product::kFuture ||
      PacketKind{packet.kind} != PacketKind::kIncremental) {
    return std::nullopt;
  }
  return packet.seq;
}

}  // namespace

void LiveMerge::AddWorld(const Record& record) {
  if (record.type == RecordType::kEpochStarted) sent_.clear();
  if (record.type == RecordType::kPacketSent)
    sent_.emplace(BodyOf<PacketSent>(record).seq, record.time);
  waiting_[kWorld].push_back(record);
}

void LiveMerge::AddMaker(const Record& record) {
  waiting_[record.actor == Actor::kFitPath ? kFitPath : kHotPath].push_back(
      record);
}

bool LiveMerge::CanPlace(const Record& arrival) const {
  const auto packet = PacketOf(arrival);
  return !packet || (!sent_.empty() && *packet <= sent_.rbegin()->first);
}

void LiveMerge::Compare(const Record& arrival) {
  const auto packet = PacketOf(arrival);
  if (!packet) return;
  const auto sent = sent_.find(*packet);
  if (sent == sent_.end()) return;
  // Packets that were slower than the fastest one say nothing, except that the
  // clocks may have moved apart since then.
  constexpr TimeNs kSlowestDrift = 100'000;  // 1 ns in so many
  const TimeNs offset = arrival.time - sent->second;
  const TimeNs drift = (arrival.time - compared_at_) / kSlowestDrift;
  offset_ = offset_ ? std::min(offset, *offset_ + drift) : offset;
  compared_at_ = arrival.time;
}

void LiveMerge::FindOffset() {
  for (const Record& record : waiting_[kHotPath]) {
    if (offset_ || !CanPlace(record)) return;
    Compare(record);
  }
}

TimeNs LiveMerge::TimeOf(Source source) const {
  const TimeNs time = waiting_[source].front().time;
  return source == kWorld ? time : time - offset_.value_or(0);
}

bool LiveMerge::IsOverdue() const {
  return std::ranges::any_of(waiting_, [](const Queue& queue) {
    return !queue.empty() && queue.back().time - queue.front().time > kSecond;
  });
}

std::vector<Record> LiveMerge::Take(bool is_end) {
  std::vector<Record> merged;
  // A run begins with the world, although the market maker may have waited for
  // it.
  Queue& world = waiting_[kWorld];
  if (!has_begun_ && !world.empty()) {
    last_ = world.front().time;
    merged.push_back(world.front());
    world.pop_front();
    has_begun_ = true;
  }
  while (has_begun_ || is_end) {
    if (!offset_) FindOffset();
    bool is_certain = offset_.has_value();
    Source first = kWorld;
    bool is_empty = true;
    for (const Source source : {kWorld, kHotPath, kFitPath}) {
      const Queue& queue = waiting_[source];
      if (queue.empty() || !CanPlace(queue.front())) is_certain = false;
      if (queue.empty()) continue;
      if (source == kHotPath && CanPlace(queue.front())) Compare(queue.front());
      if (is_empty || TimeOf(source) < TimeOf(first)) first = source;
      is_empty = false;
    }
    if (is_empty) break;
    if (!is_certain && !is_end && !IsOverdue()) break;

    Queue& queue = waiting_[first];
    Record record = queue.front();
    last_ = std::max(last_, TimeOf(first));
    record.time = last_;
    merged.push_back(record);
    queue.pop_front();
  }
  return merged;
}

}  // namespace strikeline
