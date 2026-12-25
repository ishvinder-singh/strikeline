#include "sim/results.h"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <utility>
#include <vector>

#include "base/time.h"
#include "base/types.h"
#include "journal/journal.h"
#include "journal/records.h"
#include "sim/maker_client.h"
#include "sim/simulator.h"
#include "world/world_config.h"

namespace strikeline {
namespace {

SimInput Market(const char* policy) {
  SimInput input;
  input.config.maker.vol_source = "true";
  input.config.maker.policy = policy;
  input.config.world.duration = 10 * kSecond;
  input.config.world.move_rate = 50;
  // Faster than the market maker.
  input.config.world.sniper_latency = 5 * kMicrosecond;
  return input;
}

std::vector<Record> RecordsOf(const SimInput& input) {
  MakerClient client(input.config);
  Simulator simulator(input, client);
  simulator.Run();
  EXPECT_FALSE(simulator.violation());
  const auto journal = JournalReader::Open(simulator.journal());
  std::vector<Record> records;
  for (std::size_t i = 0; journal && i < journal->size(); ++i)
    records.push_back((*journal)[i]);
  return records;
}

// Otherwise a comparison of policies would also compare their luck.
TEST(World, PathIsTheSameForEveryPolicy) {
  struct Step {
    TimeNs time;
    double value;
    bool operator==(const Step&) const = default;
  };
  std::optional<std::vector<Step>> first_path;
  std::map<std::int64_t, int> trades;
  for (const char* const policy : {"batch", "worst_first", "delete_requote",
                                   "reserve_delete", "cost_based"}) {
    std::vector<Step> path;
    std::int64_t trade_count = 0;
    for (const Record& record : RecordsOf(Market(policy))) {
      if (record.type == RecordType::kFutureMove) {
        path.push_back({.time = record.time,
                        .value = static_cast<double>(
                            BodyOf<FutureMove>(record).new_value.units())});
      } else if (record.type == RecordType::kSurfaceChange) {
        path.push_back({.time = record.time,
                        .value = BodyOf<SurfaceChange>(record).factor});
      } else if (record.type == RecordType::kMatch) {
        ++trade_count;
      }
    }
    EXPECT_GT(path.size(), 400u);
    if (!first_path) first_path = path;
    EXPECT_EQ(path, first_path) << policy;
    ++trades[trade_count];
  }
  // The policies do make a difference.
  EXPECT_GE(trades.size(), 3u);
}

TEST(World, FillsAreAttributed) {
  const SimInput input = Market("batch");
  std::int64_t ordinary = 0;
  std::int64_t snipers = 0;
  std::int64_t hedges = 0;
  std::optional<TraderOrder> last_order;
  for (const Record& record : RecordsOf(input)) {
    if (record.type == RecordType::kTraderOrder)
      last_order = BodyOf<TraderOrder>(record);
    if (record.type != RecordType::kMatch) continue;
    const auto match = BodyOf<MatchMade>(record);
    if (match.incoming_participant == kMaker) {
      EXPECT_EQ(match.instrument, kFutureId);
      hedges += match.qty;
    }
    if (match.resting_participant != kMaker) continue;
    // What the world says about the trader who caused the trade.
    ASSERT_TRUE(last_order);
    EXPECT_EQ(last_order->participant, match.incoming_participant);
    (last_order->trader == TraderKind::kSniper ? snipers : ordinary) +=
        match.qty;
  }
  EXPECT_GT(ordinary, 100);
  EXPECT_GT(snipers, 100);
  EXPECT_GT(hedges, 10);

  MakerClient client(input.config);
  Simulator simulator(input, client);
  simulator.Run();
  const auto journal = JournalReader::Open(simulator.journal());
  ASSERT_TRUE(journal);
  const MakerResults results = ComputeResults(input.config, *journal);
  EXPECT_EQ(results.ordinary_contracts, ordinary);
  EXPECT_EQ(results.sniper_contracts, snipers);
  EXPECT_EQ(results.hedge_contracts, hedges);
  // A sniper trades only if it gains.
  EXPECT_LT(results.sniper_edge, 0);
  EXPECT_GT(results.ordinary_edge, 0);
}

}  // namespace
}  // namespace strikeline
