#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>

#include "base/check.h"
#include "base/time.h"
#include "journal/records.h"
#include "sim/sim_config.h"
#include "view/live_merge.h"
#include "view/view_state.h"
#include "world/world_config.h"

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data,
                                      std::size_t size);

// Any records of a journal can be shown at any time, also if they come from the
// two files of a live run, and going back shows the same as before.
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data,
                                      std::size_t size) {
  using namespace strikeline;  // NOLINT(google-build-using-namespace)
  SimConfig config;
  config.world.strikes = 5;
  ViewedRun one_file(config);
  ViewedRun two_files(config);
  LiveMerge merge;
  std::size_t merged = 0;
  std::size_t usable = 0;
  const auto take = [&](bool is_end) {
    for (const Record& record : merge.Take(is_end)) {
      SL_CHECK(record.time >= two_files.end());
      two_files.Add(record);
      ++merged;
    }
  };
  for (; size >= sizeof(Record); size -= sizeof(Record)) {
    Record record;
    std::memcpy(&record, data, sizeof(record));
    data += sizeof(record);
    one_file.Add(record);
    if (!IsUsable(record, one_file.contracts(), 0)) continue;
    ++usable;
    if (record.actor == Actor::kWorld || record.actor == Actor::kExchange) {
      merge.AddWorld(record);
    } else {
      merge.AddMaker(record);
    }
    if (usable % 64 == 0) take(false);
  }
  take(true);
  SL_CHECK(merged == usable);
  SL_CHECK(std::ranges::is_sorted(one_file.history().budget, {},
                                  &History::Budget::time));
  for (ViewedRun* run : {&one_file, &two_files}) {
    const TimeNs middle = run->end() / 2;
    const ViewState before = run->StateAt(middle);
    const ViewState end = run->StateAt(run->end());
    SL_CHECK(end.time == run->end());
    SL_CHECK(run->StateAt(middle) == before);
  }
  return 0;
}
