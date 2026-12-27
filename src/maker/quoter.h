#ifndef STRIKELINE_MAKER_QUOTER_H_
#define STRIKELINE_MAKER_QUOTER_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "base/time.h"
#include "base/types.h"
#include "maker/maker_config.h"
#include "maker/message_budget.h"
#include "maker/order_state.h"
#include "maker/risk.h"
#include "pricing/black76.h"
#include "pricing/contracts.h"
#include "protocol/order_messages.h"

namespace strikeline {

// What the market maker should send now.
struct QuotePlan {
  // Instead of any entries.
  bool deletes_all = false;
  // In the order of sending. Each message takes as many as the exchange allows.
  std::span<const QuoteEntry> entries;
  // Something is left that waits for the message limit.
  bool needs_messages = false;
  // When the first side that waits after a rejection may be sent again.
  TimeNs next_retry = kNever;
  // Instruments with a quote that loses money at the current value.
  std::uint32_t urgent = 0;
  // Up to the last entry that replaces such a quote. Fewer than `urgent` if
  // some of them cannot change now.
  std::size_t urgent_entries = 0;
};

// Decides on the quotes: what they should be, which of them differ enough to
// spend a message, and in which order.
class Quoter {
 public:
  Quoter(const MakerConfig& config, const ExchangeRules& rules,
         const Contracts& contracts);

  struct Situation {
    TimeNs now = 0;
    std::span<const OptionPrice> prices;  // in the order of the IDs
    const Exposure& exposure;
    const RiskLimits& limits;
    const OrderState& orders;
    const MessageBudget& budget;
    double edge_rate = 0;  // price units per second
    // Expiries whose volatility is too old. Their quotes are wider.
    std::array<bool, kMaxExpiries> is_old = {};
  };
  // The caller must send what the plan says. Valid until the next call.
  QuotePlan Plan(const Situation& situation);
  // Wider quotes, for a market that the market maker does not see. Never
  // deletes all.
  QuotePlan PlanWide(Situation situation);

  // The quote that there should be, with a quantity of 0 if none.
  [[nodiscard]] OrderState::Quote Wanted(const Situation& situation,
                                         InstrumentId option, Side side) const {
    return Target(situation, option, side, HalfSpread(situation, option));
  }

  // The exchange has rejected this side. The same price has to wait.
  void OnRejected(TimeNs now, const OrderState::RejectedSide& rejected);
  // The order state has been emptied.
  void OnDisconnected();

  [[nodiscard]] Policy policy() const { return policy_; }
  // Messages that must be available before quoting starts again, after all
  // quotes have been deleted.
  [[nodiscard]] std::uint32_t messages_to_start() const {
    return messages_to_start_;
  }

 private:
  // Why a side changes, the most important first.
  enum class Reason : std::uint8_t {
    kLosesMoney,
    kNotWanted,  // because of a limit
    kEmpty,
    kImprovement,  // and what waited after a rejection
  };
  struct SideChange {
    Reason reason{};
    OrderState::Quote quote;
    std::int32_t distance = 0;  // of the old price from the target
  };
  struct Change {
    Reason reason{};
    // Of the sides that change. `edge` is that of a quote that loses money.
    double edge = 0;
    std::int32_t distance = 0;
    double loss = 0;  // edge times quantity, positive
    QuoteEntry entry;
  };
  struct Rejection {
    Price price = {};
    TimeNs until = 0;
    bool counts = false;
  };

  [[nodiscard]] double HalfSpread(const Situation& situation,
                                  InstrumentId option) const {
    const bool is_old = situation.is_old[contracts_.option(option).expiry];
    return is_old ? half_spread_ * widen_factor_ : half_spread_;
  }
  [[nodiscard]] OrderState::Quote Target(const Situation& situation,
                                         InstrumentId option, Side side,
                                         double half_spread) const;
  // Nothing if the side is good as it is, or has to wait.
  std::optional<SideChange> FindSideChange(const Situation& situation,
                                           InstrumentId option, Side side,
                                           OrderState::Quote target,
                                           double edge);
  void FindChanges(const Situation& situation);
  // The smaller, the more important. The last bits are the index.
  static std::uint64_t KeyOf(const Change& change, std::size_t index);
  void SortByImportance();
  // Puts the changes that may leave now into the plan, while more than
  // `reserve` messages are available.
  void Take(const Situation& situation, std::uint32_t reserve, bool paces);
  void PlanBatch(const Situation& situation);
  // Whether to delete everything instead of sending what is in the plan.
  [[nodiscard]] bool DeletingIsCheaper(const Situation& situation) const;
  void ForgetRejection(const QuoteEntry& entry);

  Contracts contracts_;
  Policy policy_;
  double half_spread_;
  double widen_factor_;
  double skew_;
  std::int64_t quote_size_;
  std::int64_t max_position_;
  std::int32_t requote_distance_;
  TimeNs retry_delay_;
  double pace_share_;
  double hit_rate_;
  std::size_t max_entries_;
  std::uint32_t messages_to_start_;

  QuotePlan plan_;
  std::vector<Change> changes_;      // that would be made with enough messages
  std::vector<std::uint64_t> keys_;  // working memory of SortByImportance()
  std::vector<Change> sorted_;       // the same
  double stuck_loss_ = 0;            // of losing quotes that cannot change now
  std::vector<QuoteEntry> entries_;  // of the plan
  std::vector<Rejection> rejections_;  // for each side
  InstrumentId last_sent_ = 0;         // by the policy that goes round
};

}  // namespace strikeline

#endif  // STRIKELINE_MAKER_QUOTER_H_
