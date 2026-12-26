#ifndef STRIKELINE_VIEW_LIVE_MERGE_H_
#define STRIKELINE_VIEW_LIVE_MERGE_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <vector>

#include "base/time.h"
#include "journal/records.h"

namespace strikeline {

// Brings the records of a live run into one order, while its two journals grow.
//
// Each program counts the time from its own start, and the clocks may differ by
// a few millionths. The packets of the future's feed, which both journals name,
// show how far they are apart. The fastest packet then seems to take no time,
// so what the market maker does appears a little too early.
//
// The two threads of the market maker write into its journal in turns, so each
// has a queue of its own here.
class LiveMerge {
 public:
  // In the order of the file.
  void AddWorld(const Record& record);
  void AddMaker(const Record& record);

  // The next records, with their time by the clock of the world. Those for
  // which the journals may still bring earlier ones wait, until a second of the
  // run waits. At the end nothing waits.
  [[nodiscard]] std::vector<Record> Take(bool is_end);

 private:
  using Queue = std::deque<Record>;
  enum Source : std::uint8_t { kWorld, kHotPath, kFitPath };

  // Whether the world's journal has told when the packet of this record was
  // sent, or never will.
  [[nodiscard]] bool CanPlace(const Record& arrival) const;
  // Uses a packet that has arrived to compare the clocks.
  void Compare(const Record& arrival);
  void FindOffset();
  // Of the first record that waits, by the clock of the world, as far as it is
  // known.
  [[nodiscard]] TimeNs TimeOf(Source source) const;
  // Whether a queue holds more than a second. Then another program has ended,
  // or never started.
  [[nodiscard]] bool IsOverdue() const;

  std::array<Queue, 3> waiting_;  // by Source
  std::map<std::uint64_t, TimeNs> sent_;
  // The market maker's clock minus that of the world, and when a packet last
  // confirmed it.
  std::optional<TimeNs> offset_;
  TimeNs compared_at_ = 0;
  TimeNs last_ = 0;  // of the records that have been taken
  bool has_begun_ = false;
};

}  // namespace strikeline

#endif  // STRIKELINE_VIEW_LIVE_MERGE_H_
