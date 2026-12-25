// Runs the exchange and its traders behind real sockets.

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <span>
#include <string>
#include <utility>

#include "apps/live_program.h"
#include "apps/scenario.h"
#include "commit.h"
#include "journal/journal.h"
#include "journal/records.h"
#include "live/clock.h"
#include "live/live_config.h"
#include "live/live_world.h"
#include "live/recorder.h"
#include "live/socket.h"
#include "live/state_file.h"
#include "world/world_config.h"

namespace strikeline {
namespace {

constexpr const char* kUsage =
    R"(sl_world SCENARIO [--set SECTION.KEY=VALUE]...
The section [live] says where to send the feed and where to wait for the market
maker. The program ends after world.duration, or on SIGINT or SIGTERM.)";

ExchangeState ReadState(const std::string& path) {
  if (path.empty() || !std::filesystem::exists(path)) return {};
  const std::string file = ReadFile(path);
  return ReadExchangeState(std::as_bytes(std::span(file)));
}

int Main(std::span<char* const> arguments) {
  LiveInput input = ReadLiveArguments(arguments, kUsage);
  const std::atomic<bool>& stop = StopOnSignals();
  const LiveConfig& live = input.live;
  const WorldConfig& config = input.scenario.config.world;
  const std::string text = WriteConfig(input);

  JournalRing journal(kJournalRingSize);
  // A new thread uses the same processor as the one that starts it.
  BindToProcessor(live.cpu_record);
  Recorder recorder({.journal = live.journal,
                     .wire_log = {},
                     .program = Program::kLiveWorld,
                     .seed = static_cast<std::uint64_t>(config.seed),
                     .commit = kCommit,
                     .config = text},
                    journal, nullptr);
  BindToProcessor(live.cpu_world);
  const Clock clock;
  LiveWorld world(config, std::move(input.scenario.script), live,
                  ReadState(live.state_file), clock, journal);
  std::cout << "waiting for the market maker at " << live.order_address << ":"
            << live.order_port << "\n"
            << std::flush;
  world.Run(stop);

  const Losses losses{.records = journal.dropped(),
                      .packets_not_sent = world.packets_not_sent()};
  journal.WriteLast(MakeRecord(clock.Now(), Actor::kExchange, losses));
  recorder.Finish();
  std::cout << "ended; records lost: " << losses.records
            << ", packets not sent: " << losses.packets_not_sent << "\n";
  return 0;
}

}  // namespace
}  // namespace strikeline

int main(int argc, char** argv) {
  return strikeline::RunProgram(argc, argv, strikeline::Main);
}
