#ifndef STRIKELINE_LIVE_REACTION_TIMER_H_
#define STRIKELINE_LIVE_REACTION_TIMER_H_

#include <algorithm>
#include <cstdint>
#include <limits>
#include <optional>

#include "base/time.h"
#include "journal/records.h"

namespace strikeline {

// Measures how fast the market maker protects itself after a packet. The hot
// path has no clock, so this follows the records and messages that it hands
// out, and is told the time when each one appears.
class ReactionTimer {
 public:
  // `entries_per_message`: how many quotes one message replaces.
  explicit ReactionTimer(std::uint32_t entries_per_message)
      : entries_per_message_(entries_per_message) {}

  void OnPacket(TimeNs now) {
    now_ = now;
    timing_ = {};
  }
  // Whether the time of this record or message matters. Otherwise the caller
  // need not look at the clock.
  [[nodiscard]] static bool WantsTimeOf(const Record& record) {
    return record.type == RecordType::kRepriced;
  }
  [[nodiscard]] bool WantsTimeOfCall() const { return has_unsent_; }

  void OnRecord(const Record& record, TimeNs time) {
    if (record.type == RecordType::kRepriced) {
      timing_.packet = BodyOf<Repriced>(record).packet;
      timing_.priced = Since(time);
    } else if (record.type == RecordType::kPolicyRun) {
      const auto run = BodyOf<PolicyRun>(record);
      // The quotes that lose money come first. If some of them cannot change
      // now, this also counts messages that only improve quotes.
      const std::uint32_t needed =
          run.deletes_all != 0
              ? 1
              : (run.urgent + entries_per_message_ - 1) / entries_per_message_;
      urgent_messages_ = run.urgent > 0 ? std::min(needed, run.messages) : 0;
    }
  }
  // The next call will send this message.
  void OnMessage(std::uint32_t request) {
    if (urgent_messages_ == 0) return;
    --urgent_messages_;
    has_unsent_ = true;
    timing_.last_request = request;
    ++timing_.messages;
  }
  // The call that sent all messages so far has returned.
  void OnSent(TimeNs time) {
    if (!has_unsent_) return;
    has_unsent_ = false;
    timing_.last_sent = Since(time);
    if (timing_.first_sent == 0) timing_.first_sent = timing_.last_sent;
  }

  // At the end of the event. Nothing if the market maker did not have to
  // protect itself, or could not.
  [[nodiscard]] std::optional<ReactionTiming> Finish() {
    urgent_messages_ = 0;
    if (timing_.priced == 0 || timing_.messages == 0) return std::nullopt;
    return timing_;
  }

 private:
  [[nodiscard]] std::uint32_t Since(TimeNs time) const {
    return static_cast<std::uint32_t>(std::clamp<TimeNs>(
        time - now_, 1, std::numeric_limits<std::uint32_t>::max()));
  }

  std::uint32_t entries_per_message_;
  std::uint32_t urgent_messages_ = 0;  // still to come
  bool has_unsent_ = false;            // urgent ones, for the next call
  TimeNs now_ = 0;                     // of the event
  ReactionTiming timing_;
};

}  // namespace strikeline

#endif  // STRIKELINE_LIVE_REACTION_TIMER_H_
