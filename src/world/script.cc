#include "world/script.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "base/text.h"
#include "base/time.h"
#include "base/types.h"
#include "exchange/matching.h"
#include "journal/records.h"
#include "world/world.h"
#include "world/world_config.h"

namespace strikeline {
namespace {

// Calls on_fields(time, fields) for each line. Every line has `count` fields
// and starts with a time, and the times must not go back.
template <class OnFields>
std::string ReadScript(std::string_view text, std::size_t count,
                       OnFields on_fields) {
  TimeNs last = 0;
  return ForEachLine(text, [&](std::string_view line) -> std::string {
    const std::vector<std::string_view> fields = SplitFields(line);
    if (fields.size() != count)
      return "expected " + std::to_string(count) + " fields";
    TimeNs time = 0;
    std::string error = ParseTime(fields[0], time);
    if (!error.empty()) return error;
    if (time < last) return "the times must ascend";
    last = time;
    return on_fields(time, fields);
  });
}

}  // namespace

std::string ReadMoves(std::string_view text, WorldScript& script) {
  std::vector<ScriptedMove>& moves = script.moves.emplace();
  return ReadScript(
      text, 2,
      [&](TimeNs time,
          const std::vector<std::string_view>& fields) -> std::string {
        std::int64_t value = 0;
        std::string error = Parse(fields[1], value);
        if (!error.empty()) return error;
        if (!IsFutureValue(value))
          return Quote(fields[1]) + " is not a value of the future";
        moves.push_back(
            {.time = time, .value = Price(static_cast<std::int32_t>(value))});
        return {};
      });
}

std::string ReadTrades(std::string_view text, const WorldConfig& world,
                       WorldScript& script) {
  const auto option_count =
      static_cast<std::int64_t>(MakeExchangeConfig(world).option_count);
  std::vector<ScriptedTrade>& trades = script.trades.emplace();
  return ReadScript(
      text, 5,
      [&](TimeNs time,
          const std::vector<std::string_view>& fields) -> std::string {
        ScriptedTrade trade{.time = time};
        if (fields[1] == "sniper") {
          trade.trader = TraderKind::kSniper;
          if (world.snipers == 0) return "there is no sniper";
        } else if (fields[1] != "ordinary") {
          return Quote(fields[1]) + " is neither 'ordinary' nor 'sniper'";
        }
        std::int64_t instrument = 0;
        std::int64_t qty = 0;
        std::string error = Parse(fields[2], instrument);
        if (error.empty()) error = Parse(fields[4], qty);
        if (!error.empty()) return error;
        if (instrument < 0 || instrument > option_count)
          return Quote(fields[2]) + " is not an instrument";
        if (qty < 1 || qty > kMaxOrderQty)
          return Quote(fields[4]) + " is not a quantity";
        trade.instrument = static_cast<InstrumentId>(instrument);
        trade.qty = static_cast<Qty>(qty);
        if (fields[3] == "sell") {
          trade.side = Side::kAsk;
        } else if (fields[3] != "buy") {
          return Quote(fields[3]) + " is neither 'buy' nor 'sell'";
        }
        trades.push_back(trade);
        return {};
      });
}

std::string Describe(const ScriptedMove& move) {
  return std::to_string(move.time) + "ns, " +
         std::to_string(move.value.units());
}

std::string Describe(const ScriptedTrade& trade) {
  return std::to_string(trade.time) + "ns, " +
         (trade.trader == TraderKind::kSniper ? "sniper" : "ordinary") + ", " +
         std::to_string(trade.instrument) + ", " +
         (trade.side == Side::kAsk ? "sell" : "buy") + ", " +
         std::to_string(trade.qty);
}

}  // namespace strikeline
