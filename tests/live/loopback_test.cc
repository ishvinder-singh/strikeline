#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <string>
#include <thread>
#include <utility>

#include "apps/scenario.h"
#include "base/ring.h"
#include "base/types.h"
#include "journal/journal.h"
#include "live/clock.h"
#include "live/kernel_receiver.h"
#include "live/live_config.h"
#include "live/live_fitter.h"
#include "live/live_maker.h"
#include "live/live_world.h"
#include "live/path_links.h"
#include "live/recorder.h"
#include "live/wire_log.h"
#include "maker/hot_path.h"
#include "maker/maker_config.h"
#include "pricing/contracts.h"
#include "sim/sim_config.h"
#include "tests/allocations.h"
#include "world/world_config.h"

namespace strikeline {
namespace {

// Of this thread.
std::uint64_t Allocations() {
#ifdef SL_COUNTS_ALLOCATIONS
  return thread_allocations;
#else
  return 0;
#endif
}

// The thread of the hot path or of the fit path calls this all the time. So it
// can see how much memory that thread has asked for since its first call.
class CountingReceiver {
 public:
  CountingReceiver(const LiveConfig& live, Product channel)
      : receiver_(live, channel) {}

  template <class Handler>
  int Poll(Handler&& handler) {
    if (polls_++ == 0) before_ = Allocations();
    count_ = Allocations() - before_;
    const int packets = receiver_.Poll(std::forward<Handler>(handler));
    packets_ += packets;
    return packets;
  }

  [[nodiscard]] std::int64_t packets() const { return packets_; }
  [[nodiscard]] std::uint64_t allocations_since_start() const { return count_; }

 private:
  KernelReceiver receiver_;
  std::int64_t polls_ = 0;
  std::int64_t packets_ = 0;
  std::uint64_t before_ = 0;
  std::uint64_t count_ = 0;
};

// Both programs as threads of one process, so that one tool sees all threads.
TEST(Loopback, MakerDoesNotAllocateAfterStart) {
  LiveInput input =
      ReadLiveScenario(SL_SOURCE_DIR "/scenarios/live.ini",
                       {"world.duration=5s", "world.move_rate=200",
                        "live.feed_port=22000", "live.order_port=22010"});
  const SimConfig& config = input.scenario.config;
  JournalRing world_journal(1 << 16);
  JournalRing maker_journal(1 << 16);
  JournalRing fit_journal(1 << 16);
  Ring<WireCell> cells(1 << 16);
  Ring<WireCell> fit_cells(1 << 16);
  WireLog wire_log(cells);
  WireLog fit_log(fit_cells);
  // The recorders look into the records only if they have a file.
  const std::string path = ::testing::TempDir() + "loopback_";
  Recorder world_recorder({.journal = path + "world.slj",
                           .wire_logs = {},
                           .program = Program::kLiveWorld,
                           .seed = 1,
                           .commit = {},
                           .config = {}},
                          {&world_journal});
  Recorder maker_recorder(
      {.journal = path + "maker.slj",
       .wire_logs = {{.path = path + "maker.slw", .ring = &cells},
                     {.path = path + "fit.slw", .ring = &fit_cells}},
       .program = Program::kLiveMaker,
       .seed = 1,
       .commit = {},
       .config = {}},
      {&maker_journal, &fit_journal});

  std::atomic<bool> stop_world = false;
  std::atomic<bool> stop_maker = false;
  const Clock clock;
  LiveWorld world(config.world, std::move(input.scenario.script), input.live,
                  {}, clock, world_journal);
  std::thread world_thread([&] { world.Run(stop_world); });
  const ExchangeRules rules = MakeExchangeRules(config.world);
  const Contracts contracts = MakeContracts(config.world);
  PathLinks links;
  CountingReceiver fit_receiver(input.live, Product::kOptions);
  LiveFitter<CountingReceiver> fitter(config.maker, rules, contracts,
                                      fit_receiver, clock, fit_journal, fit_log,
                                      links);
  CountingReceiver receiver(input.live, Product::kFuture);
  LiveMaker<CountingReceiver> maker(config.maker, rules, contracts, {},
                                    input.live, receiver, clock, maker_journal,
                                    wire_log, links);
  KillReason reason{};
  std::thread maker_thread([&] { reason = maker.Run(stop_maker); });

  std::this_thread::sleep_for(std::chrono::milliseconds{4'000});
  stop_maker = true;
  maker_thread.join();
  fitter.Finish();
  stop_world = true;
  world_thread.join();
  world_recorder.Finish();
  maker_recorder.Finish();

#ifdef SL_COUNTS_ALLOCATIONS
  EXPECT_GT(Allocations(), 0u);  // this thread has allocated
#endif
  EXPECT_EQ(receiver.allocations_since_start(), 0u);
  EXPECT_EQ(fit_receiver.allocations_since_start(), 0u);
  EXPECT_EQ(reason, KillReason::kOperator);
  EXPECT_GT(receiver.packets(), 1'000);
  EXPECT_GT(fit_receiver.packets(), 1'000);
  EXPECT_EQ(world_journal.dropped(), 0u);
  EXPECT_EQ(maker_journal.dropped(), 0u);
  EXPECT_EQ(fit_journal.dropped(), 0u);
  EXPECT_EQ(wire_log.dropped(), 0u);
  EXPECT_EQ(fit_log.dropped(), 0u);
}

}  // namespace
}  // namespace strikeline
