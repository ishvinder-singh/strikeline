// The market maker's fit of the volatility in a whole simulation.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <vector>

#include "base/time.h"
#include "journal/journal.h"
#include "journal/records.h"
#include "maker/hot_path.h"
#include "sim/faults.h"
#include "sim/maker_client.h"
#include "sim/simulator.h"

namespace strikeline {
namespace {

using testing::ElementsAre;

constexpr TimeNs kFitCost = 3 * kMillisecond;

// Only the volatility changes, and all delays but that of the fit are 0.
SimInput QuietInput(const char* faults) {
  SimInput input;
  input.config.world.move_rate = 0;
  input.config.world.taker_rate = 0;
  input.config.world.duration = 500 * kMillisecond;
  input.config.delay_line_a = 0;
  input.config.delay_line_b = 0;
  input.config.delay_jitter = 0;
  input.config.cost_event = 0;
  input.config.cost_reprice = 0;
  input.config.cost_message = 0;
  input.config.fit_cost = kFitCost;
  EXPECT_EQ(ReadFaults(faults, input.faults), "");
  return input;
}

struct Times {
  std::vector<TimeNs> fits;  // of all expiries
  std::vector<TimeNs> repriced;
  TimeNs surface_known = -1;  // the first time
};

Times TimesOf(const SimInput& input) {
  MakerClient client(input.config);
  Simulator simulator(input, client);
  simulator.Run();
  EXPECT_FALSE(simulator.violation());
  Times times;
  const auto journal = JournalReader::Open(simulator.journal());
  bool lacks_surface = false;
  for (std::size_t i = 0; journal && i < journal->size(); ++i) {
    const Record record = (*journal)[i];
    if (record.type == RecordType::kFitDone &&
        BodyOf<FitDone>(record).expiry == 2) {
      times.fits.push_back(record.time);
    } else if (record.type == RecordType::kRepriced) {
      times.repriced.push_back(record.time);
    } else if (record.type == RecordType::kMakerStateChange) {
      const auto state = BodyOf<MakerStateChange>(record).state;
      const bool now_lacks_it =
          state == static_cast<std::uint32_t>(MakerState::kNoSurface);
      if (lacks_surface && !now_lacks_it) times.surface_known = record.time;
      lacks_surface = now_lacks_it;
    }
  }
  return times;
}

constexpr TimeNs Milliseconds(TimeNs count) { return count * kMillisecond; }

TEST(Fit, TakesEffectAfterItsCost) {
  const Times times = TimesOf(QuietInput(""));
  EXPECT_THAT(times.fits, ElementsAre(Milliseconds(35), Milliseconds(135),
                                      Milliseconds(235), Milliseconds(335),
                                      Milliseconds(435)));
  EXPECT_THAT(times.repriced, ElementsAre(Milliseconds(38), Milliseconds(138),
                                          Milliseconds(238), Milliseconds(338),
                                          Milliseconds(438)));
  EXPECT_EQ(times.surface_known, Milliseconds(38));
}

TEST(Fit, CanHaveNoResultsForATime) {
  const Times times = TimesOf(QuietInput("100ms, F13, -, 150ms"));
  EXPECT_THAT(times.repriced, ElementsAre(Milliseconds(38), Milliseconds(338),
                                          Milliseconds(438)));
}

// The process starts again between the fit and its result.
TEST(Fit, IsForgottenByANewProcess) {
  const Times times = TimesOf(QuietInput("36ms, F11, -, -"));
  EXPECT_THAT(times.fits,
              ElementsAre(Milliseconds(35), testing::Ge(Milliseconds(71)),
                          testing::Ge(Milliseconds(171)),
                          testing::Ge(Milliseconds(271)),
                          testing::Ge(Milliseconds(371)),
                          testing::Ge(Milliseconds(471))));
  ASSERT_FALSE(times.repriced.empty());
  EXPECT_EQ(times.repriced[0], times.fits[1] + kFitCost);
}

}  // namespace
}  // namespace strikeline
