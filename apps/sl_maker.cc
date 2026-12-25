// Runs the market maker against an exchange behind real sockets.

#include <atomic>
#include <cstdint>
#include <iostream>
#include <span>
#include <string>

#include "apps/live_program.h"
#include "apps/scenario.h"
#include "base/ring.h"
#include "base/types.h"
#include "commit.h"
#include "journal/journal.h"
#include "journal/records.h"
#include "live/clock.h"
#include "live/kernel_receiver.h"
#include "live/live_config.h"
#include "live/live_maker.h"
#include "live/recorder.h"
#include "live/socket.h"
#include "live/wire_log.h"
#include "maker/hot_path.h"
#include "sim/sim_config.h"
#include "world/world_config.h"

namespace strikeline {
namespace {

constexpr const char* kUsage =
    R"(sl_maker SCENARIO [--set SECTION.KEY=VALUE]...
The section [live] says where the exchange is. On SIGINT or SIGTERM, the program
deletes its quotes and ends. The exit status is 1 if its kill switch acted.)";

int Main(std::span<char* const> arguments) {
  const LiveInput input = ReadLiveArguments(arguments, kUsage);
  const std::atomic<bool>& stop = StopOnSignals();
  const LiveConfig& live = input.live;
  const SimConfig& config = input.scenario.config;
  if (config.maker.vol_source != "true" || config.world.surface_sd != 0) {
    throw UserError(
        "sl_maker needs vol_source = true and surface_sd = 0, because it "
        "cannot measure the volatility yet");
  }
  const std::string text = WriteConfig(input);

  JournalRing journal(kJournalRingSize);
  Ring<WireCell> cells(kJournalRingSize);
  WireLog wire_log(cells);
  // A new thread uses the same processor as the one that starts it.
  BindToProcessor(live.cpu_record);
  Recorder recorder({.journal = live.journal,
                     .wire_log = live.wire_log,
                     .program = Program::kLiveMaker,
                     .seed = static_cast<std::uint64_t>(config.world.seed),
                     .commit = kCommit,
                     .config = text},
                    journal, &cells);
  BindToProcessor(live.cpu_hot);
  const Clock clock;
  KernelReceiver receiver(live, Product::kFuture);
  std::cout << "receive buffers of " << receiver.buffer_size() << " bytes\n"
            << std::flush;
  LiveMaker<KernelReceiver> maker(config.maker, MakeExchangeRules(config.world),
                                  MakeContracts(config.world),
                                  MakeSurface(config.world), live, receiver,
                                  clock, journal, wire_log);
  const KillReason reason = maker.Run(stop);

  const Losses losses{.records = journal.dropped(),
                      .wire_log_entries = wire_log.dropped(),
                      .packets_dropped = receiver.dropped()};
  journal.WriteLast(MakeRecord(clock.Now(), Actor::kHotPath, losses));
  recorder.Finish();
  std::cout << "ended for reason " << static_cast<int>(reason)
            << "; records lost: " << losses.records
            << ", log entries lost: " << losses.wire_log_entries
            << ", packets dropped by the kernel: " << losses.packets_dropped
            << "\n";
  return reason == KillReason::kOperator ? 0 : 1;
}

}  // namespace
}  // namespace strikeline

int main(int argc, char** argv) {
  return strikeline::RunProgram(argc, argv, strikeline::Main);
}
