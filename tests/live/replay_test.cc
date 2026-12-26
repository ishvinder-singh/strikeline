#include "live/replay.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "apps/scenario.h"
#include "base/time.h"
#include "live/wire_log.h"
#include "sim/faults.h"
#include "sim/sim_config.h"
#include "sim/simulator.h"
#include "tests/live/logging_client.h"
#include "world/world_config.h"

namespace strikeline {
namespace {

using ::testing::HasSubstr;
using ::testing::IsEmpty;

SimInput HostileRun(std::uint64_t seed) {
  SimInput input = ReadScenario(SL_SOURCE_DIR "/scenarios/stress.ini", {});
  input.config.world.duration = 4 * kSecond;
  input.config.world.seed = static_cast<std::int64_t>(seed);
  DrawSettings(seed, input.config);
  input.config.maker.vol_source = "fitted";
  input.faults = DrawFaults("hostile", seed, input.config.world.duration,
                            /*fits=*/true);
  return input;
}

using ReplayPath = decltype(&ReplayHotPath);

ReplayResult ReplayWith(const SimConfig& config, std::span<const std::byte> log,
                        ReplayPath replay = ReplayHotPath) {
  return replay(log, config.maker, MakeExchangeRules(config.world),
                MakeContracts(config.world));
}

TEST(Replay, SendsTheSameBytes) {
  std::int64_t messages = 0;
  std::int64_t surfaces = 0;
  std::size_t processes = 0;
  for (std::uint64_t seed = 1; seed <= 20; ++seed) {
    SCOPED_TRACE(seed);
    const SimInput input = HostileRun(seed);
    LoggingClient client(input.config);
    client.lacks_room = true;
    Simulator simulator(input, client);
    simulator.Run();
    for (const auto& log : client.fit_logs()) {
      const ReplayResult result = ReplayWith(input.config, log, ReplayFitPath);
      EXPECT_THAT(result.error, IsEmpty());
      EXPECT_GT(result.events, 0);
      surfaces += result.messages;
    }
    for (const auto& log : client.hot_logs()) {
      const ReplayResult result = ReplayWith(input.config, log);
      EXPECT_THAT(result.error, IsEmpty());
      EXPECT_GT(result.events, 0);
      messages += result.messages;
      ++processes;
    }
  }
  EXPECT_GT(messages, 1'000);
  EXPECT_GT(surfaces, 100);
  EXPECT_GT(processes, 20u);  // some have restarted
}

TEST(Replay, NamesTheFirstDifference) {
  const SimInput input = HostileRun(1);
  LoggingClient client(input.config);
  Simulator simulator(input, client);
  simulator.Run();
  const std::vector<std::byte>& log = client.hot_logs().front();
  ASSERT_THAT(ReplayWith(input.config, log).error, IsEmpty());

  // Another market maker sends something else.
  SimConfig other = input.config;
  other.maker.half_spread += 20;
  EXPECT_THAT(ReplayWith(other, log).error, HasSubstr("sends another one"));

  // Another fit path trusts its curves for longer.
  other.maker.max_surface_age += kMillisecond;
  EXPECT_THAT(ReplayWith(other, client.fit_logs().front(), ReplayFitPath).error,
              HasSubstr("sends another one"));

  // The first three cells hold the start, a surface or packet, and more.
  std::vector<std::byte> hole = log;
  hole.erase(hole.begin() + sizeof(WireCell),
             hole.begin() + 2 * sizeof(WireCell));
  EXPECT_THAT(ReplayWith(input.config, hole).error, HasSubstr("missing"));

  // A file that ends anywhere is good.
  for (const std::size_t size :
       {log.size() / 2, log.size() - 1, std::size_t{100}, std::size_t{0}}) {
    const auto part = std::span(log).first(size);
    EXPECT_THAT(ReplayWith(input.config, part).error, IsEmpty());
  }
}

}  // namespace
}  // namespace strikeline
