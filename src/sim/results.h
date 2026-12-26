#ifndef STRIKELINE_SIM_RESULTS_H_
#define STRIKELINE_SIM_RESULTS_H_

#include <cstdint>
#include <string>
#include <vector>

#include "base/time.h"
#include "journal/journal.h"
#include "sim/sim_config.h"

namespace strikeline {

// How well the market maker did in a run. Prices and edges are in price units.
//
// The edge of a trade is what the market maker gains by it, measured at the
// option's true value at that moment, times the quantity. A resting quote is
// stale while a trade with it would have a negative edge. A stale episode lasts
// for as long as there is at least one such quote.
struct MakerResults {
  // Trades with the market maker's quotes
  std::int64_t ordinary_trades = 0;
  std::int64_t ordinary_contracts = 0;
  double ordinary_edge = 0;
  std::int64_t sniper_trades = 0;
  std::int64_t sniper_contracts = 0;
  double sniper_edge = 0;
  // Sides of quotes that it has sent, and those of them that the exchange has
  // rejected although it accepted the message
  std::int64_t sent_sides = 0;
  std::int64_t rejected_sides = 0;
  // Its fits of the volatility of one expiry. The error of an accepted curve is
  // its distance from the true volatility at a strike, in percentage points.
  std::int64_t fits = 0;
  std::int64_t rejected_fits = 0;
  double mean_vol_error = 0;  // over all accepted curves and strikes
  double largest_vol_error = 0;
  // Its own orders in the future, and how far their prices were from the
  // middle, in ticks times contracts
  std::int64_t hedge_contracts = 0;
  double hedge_ticks = 0;

  // Gaps in the future's feed, and those that began while it was quoting
  std::int64_t gaps = 0;
  std::int64_t gaps_while_quoting = 0;

  TimeNs duration = 0;
  std::int64_t sides = 0;         // two for each option
  TimeNs live_time = 0;           // summed over the sides with a quote
  TimeNs good_live_time = 0;      // the same without stale quotes
  std::vector<TimeNs> episodes;   // the lengths, in the order of the episodes
  std::int64_t hit_episodes = 0;  // in which a sniper traded
};

// Everything comes from the journal, so another program can check it.
[[nodiscard]] MakerResults ComputeResults(const SimConfig& config,
                                          const JournalReader& journal);

// One line of JSON.
[[nodiscard]] std::string ToJson(const MakerResults& results);

}  // namespace strikeline

#endif  // STRIKELINE_SIM_RESULTS_H_
