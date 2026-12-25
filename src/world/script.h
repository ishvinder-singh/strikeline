#ifndef STRIKELINE_WORLD_SCRIPT_H_
#define STRIKELINE_WORLD_SCRIPT_H_

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "base/time.h"
#include "base/types.h"
#include "journal/records.h"
#include "world/world_config.h"

namespace strikeline {

struct ScriptedMove {
  TimeNs time = 0;
  Price value = {};  // the future's new value
};

// An immediate-or-cancel order at the best price of the other side.
struct ScriptedTrade {
  TimeNs time = 0;
  TraderKind trader = TraderKind::kOrdinary;
  InstrumentId instrument = 0;
  Side side = Side::kBid;
  Qty qty = 0;
};

// What replaces the random moves, or the random takers and the snipers.
struct WorldScript {
  std::optional<std::vector<ScriptedMove>> moves;
  std::optional<std::vector<ScriptedTrade>> trades;
};

// Lines like "50300us, 499025". Returns an error message or an empty string.
[[nodiscard]] std::string ReadMoves(std::string_view text, WorldScript& script);
// Lines like "50320us, ordinary, 3, sell, 1". The instrument is a number.
[[nodiscard]] std::string ReadTrades(std::string_view text,
                                     const WorldConfig& world,
                                     WorldScript& script);

// Such lines, without their ends.
[[nodiscard]] std::string Describe(const ScriptedMove& move);
[[nodiscard]] std::string Describe(const ScriptedTrade& trade);

}  // namespace strikeline

#endif  // STRIKELINE_WORLD_SCRIPT_H_
