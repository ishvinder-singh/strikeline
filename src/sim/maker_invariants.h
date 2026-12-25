#ifndef STRIKELINE_SIM_MAKER_INVARIANTS_H_
#define STRIKELINE_SIM_MAKER_INVARIANTS_H_

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "base/time.h"
#include "base/types.h"
#include "exchange/exchange.h"
#include "journal/records.h"
#include "maker/hot_path.h"
#include "protocol/order_messages.h"
#include "protocol/stream_decoder.h"
#include "sim/invariants.h"
#include "sim/sim_config.h"

namespace strikeline {

// Watches what must hold for the market maker in every run, whatever goes
// wrong in it. Keeps the first violation:
//
//   position       it knows its positions
//   quotes         it knows every quote that may rest at the exchange, and with
//                  nothing on its way, both know the same quotes
//   max_position   no position is ever larger than allowed, nor would be after
//                  a trade with the quote that rests
//   reserve        it can always delete its quotes, if the policy says so
//   message        the exchange never gets a message that makes no sense
//   limit          the exchange never rejects a message for its limit, unless
//                  the delays vary by more than the market maker allows for, or
//                  a stall has just let several messages arrive at once
//   delete_all     nothing rests after all quotes have been deleted
//   kill_switch    never acts, because every fault can be handled
//   recovery       it is never without quotes for long, except during faults
//   and
//                  while it needs its messages for hedges
class MakerInvariants {
 public:
  explicit MakerInvariants(const SimConfig& config);

  void OnRecord(const Record& record);
  // A new connection, with an empty byte stream in both directions.
  void OnConnected();
  // One whole message reaches the exchange.
  void OnRequest(TimeNs now, std::span<const std::byte> message);
  // Bytes leave the exchange.
  void OnResponse(std::span<const std::byte> bytes);
  void OnRestart();
  // A fault does harm until this time.
  void OnHarm(TimeNs until);
  // The connection holds back everything until this time.
  void OnStall(TimeNs until);

  // Something has happened at one of the two ends. `is_connected`: both think
  // that they are connected to each other.
  void Check(TimeNs now, const HotPath& maker, const Exchange& exchange,
             bool is_connected);
  // `allowed` after the last harm, the market maker must have quoted again, and
  // from then on at least that often.
  // `books_are_complete`: all its feed handlers are in sync.
  void CheckRecovery(TimeNs now, TimeNs allowed, bool books_are_complete,
                     const HotPath& maker, const Exchange& exchange);

  [[nodiscard]] const std::optional<Violation>& violation() const {
    return violation_;
  }

 private:
  struct LoggedFill {
    std::uint32_t seq = 0;
    InstrumentId instrument = 0;
    Qty change = 0;  // of the position
  };

  [[nodiscard]] std::string FindErrorIn(
      std::span<const std::byte> message) const;
  void OnMatch(TimeNs now, const MatchMade& match);
  void CheckPositions(TimeNs now, const HotPath& maker);
  void CheckQuotes(TimeNs now, const HotPath& maker, const Exchange& exchange);
  // Whether this share of the quotes that it wants rests.
  [[nodiscard]] bool HasRecovered(TimeNs now, int percent, const HotPath& maker,
                                  const Exchange& exchange) const;
  void Fail(std::string invariant, TimeNs now, std::string what);

  std::size_t option_count_;
  std::size_t max_entries_;
  std::int64_t max_position_;
  bool has_messages_to_spare_;  // enough to replace all quotes twice
  bool has_allowance_;          // for delays that vary
  TimeNs limit_window_;
  TimeNs largest_delay_;

  std::optional<Violation> violation_;
  bool must_check_ = false;
  bool is_out_ = false;  // the market maker, for lack of messages

  // At the exchange
  std::vector<std::int64_t> positions_;  // from the records of its matches
  std::vector<LoggedFill> fills_;        // from the messages about them
  TimeNs protected_until_ = 0;           // see HasRecovered
  bool all_deleted_ = false;             // and no mass quote since
  std::uint32_t next_request_ = 1;
  std::uint32_t last_response_ = 0;  // its number
  StreamDecoder decoder_{Sender::kExchange};

  // What the market maker should know: the first of these fills
  std::size_t delivered_ = 0;
  std::vector<std::int64_t> known_positions_;
  std::uint32_t last_received_ = 0;  // the number of the last response

  TimeNs stalled_until_ = 0;  // and as long as this may cause rejections
  TimeNs harmed_until_ = 0;
  TimeNs hedged_at_ = 0;     // the last time while it was out
  TimeNs recovered_at_ = 0;  // when it last quoted as it should
  TimeNs next_look_ = 0;
};

}  // namespace strikeline

#endif  // STRIKELINE_SIM_MAKER_INVARIANTS_H_
