// Runs the market maker against an exchange behind real sockets.

#include <atomic>
#include <cstdint>
#include <iostream>
#include <optional>
#include <span>
#include <string>

#include "apps/live_program.h"
#include "apps/scenario.h"
#include "base/ring.h"
#include "base/types.h"
#include "bypass/afxdp_receiver.h"
#include "commit.h"
#include "journal/journal.h"
#include "journal/records.h"
#include "live/clock.h"
#include "live/kernel_receiver.h"
#include "live/live_config.h"
#include "live/live_fitter.h"
#include "live/live_maker.h"
#include "live/path_links.h"
#include "live/recorder.h"
#include "live/socket.h"
#include "live/wire_log.h"
#include "maker/hot_path.h"
#include "maker/maker_config.h"
#include "pricing/contracts.h"
#include "pricing/vol_surface.h"
#include "sim/sim_config.h"
#include "world/world_config.h"

namespace strikeline {
namespace {

constexpr const char* kUsage =
    R"(sl_maker SCENARIO [--set SECTION.KEY=VALUE]...
The section [live] says where the exchange is. On SIGINT or SIGTERM, the program
deletes its quotes and ends. The exit status is 1 if its kill switch acted.)";

// Trades with the future's feed from `receiver`. Returns the exit status.
template <class Receiver>
int Trade(const LiveInput& input, const std::optional<VolSurface>& surface,
          Receiver& receiver, const std::atomic<bool>& stop) {
  const LiveConfig& live = input.live;
  const SimConfig& config = input.scenario.config;
  const Contracts contracts = MakeContracts(config.world);
  const ExchangeRules rules = MakeExchangeRules(config.world);
  const std::string text = WriteConfig(input);

  JournalRing journal(kJournalRingSize);
  JournalRing fit_journal(kJournalRingSize);
  Ring<WireCell> cells(kJournalRingSize);
  Ring<WireCell> fit_cells(kJournalRingSize);
  WireLog wire_log(cells);
  WireLog fit_log(fit_cells);
  // A new thread uses the same processor as the one that starts it.
  BindToProcessor(live.cpu_record);
  Recorder recorder({.journal = live.journal,
                     .wire_logs = {{.path = live.wire_log, .ring = &cells},
                                   {.path = live.fit_log, .ring = &fit_cells}},
                     .program = Program::kLiveMaker,
                     .seed = static_cast<std::uint64_t>(config.world.seed),
                     .commit = kCommit,
                     .config = text},
                    {&journal, &fit_journal});
  const Clock clock;
  PathLinks links;
  BindToProcessor(live.cpu_fit);
  KernelReceiver fit_receiver(live, Product::kOptions);
  LiveFitter<KernelReceiver> fitter(config.maker, rules, contracts,
                                    fit_receiver, clock, fit_journal, fit_log,
                                    links);
  BindToProcessor(live.cpu_hot);
  LiveMaker<Receiver> maker(config.maker, rules, contracts, surface, live,
                            receiver, clock, journal, wire_log, links);
  const KillReason reason = maker.Run(stop);
  fitter.Finish();

  const FeedReceived received = receiver.Finish();
  journal.Write(MakeRecord(clock.Now(), Actor::kHotPath, received));
  const Losses losses{
      .records = journal.dropped() + fit_journal.dropped(),
      .wire_log_entries = wire_log.dropped() + fit_log.dropped(),
      .packets_dropped = received.dropped + fit_receiver.dropped()};
  journal.WriteLast(MakeRecord(clock.Now(), Actor::kHotPath, losses));
  recorder.Finish();
  std::cout << "ended for reason " << static_cast<int>(reason)
            << "; records lost: " << losses.records
            << ", log entries lost: " << losses.wire_log_entries
            << ", packets dropped by the kernel: " << losses.packets_dropped
            << "\n";
  return reason == KillReason::kOperator ? 0 : 1;
}

int Main(std::span<char* const> arguments) {
  const LiveInput input = ReadLiveArguments(arguments, kUsage);
  const std::atomic<bool>& stop = StopOnSignals();
  const SimConfig& config = input.scenario.config;
  std::optional<VolSurface> surface;
  const VolSource source = VolSourceOf(config.maker);
  if (source == VolSource::kTrue) {
    if (config.world.surface_sd != 0) {
      throw UserError(
          "vol_source = true needs surface_sd = 0, because nobody tells "
          "sl_maker how the true volatility changes");
    }
    surface = MakeSurface(config.world);
  } else if (source == VolSource::kFixed) {
    surface = MakeFixedSurface(config.maker, MakeContracts(config.world));
  }

  const auto trade = [&](auto& receiver) {
    std::cout << "the future's feed comes through " << receiver.Describe()
              << "\n"
              << std::flush;
    return Trade(input, surface, receiver, stop);
  };
  if (input.live.receiver == "afxdp")
    return trade(*AfXdpReceiver::Open(input.live));
  KernelReceiver receiver(input.live, Product::kFuture);
  return trade(receiver);
}

}  // namespace
}  // namespace strikeline

int main(int argc, char** argv) {
  return strikeline::RunProgram(argc, argv, strikeline::Main);
}
