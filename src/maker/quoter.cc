#include "maker/quoter.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <utility>

#include "base/time.h"
#include "base/types.h"
#include "maker/maker_config.h"
#include "maker/order_state.h"
#include "pricing/black76.h"
#include "pricing/contracts.h"
#include "protocol/order_messages.h"

namespace strikeline {
namespace {

constexpr std::int32_t kTick = TickOf(Product::kOptions);

// Of the keys that changes are sorted by.
constexpr int kIndexBits = 10;
constexpr std::uint64_t kIndexMask = (1 << kIndexBits) - 1;
static_assert(kMaxOptions <= 1 << kIndexBits);

std::size_t SlotOf(InstrumentId option, Side side) {
  return 2 * (option - std::size_t{1}) + IndexOf(side);
}

// What a contract of this quote earns if it trades at the current value.
double EdgeOf(Side side, Price price, double value) {
  return side == Side::kBid ? value - price.units() : price.units() - value;
}

}  // namespace

Quoter::Quoter(const MakerConfig& config, std::size_t max_entries,
               const Contracts& contracts)
    : contracts_(contracts),
      policy_(PolicyOf(config)),
      half_spread_(config.half_spread),
      widen_factor_(config.widen_factor),
      skew_(config.skew),
      quote_size_(config.quote_size),
      max_position_(config.max_position),
      requote_distance_(static_cast<std::int32_t>(config.requote_ticks) *
                        kTick),
      retry_delay_(config.retry_delay),
      pace_share_(config.pace_share),
      hit_rate_(config.hit_rate),
      max_entries_(max_entries),
      messages_to_start_(
          KeepsAMessage(policy_)
              ? static_cast<std::uint32_t>(
                    (contracts.option_count() + max_entries - 1) / max_entries +
                    1)
              : 1),
      rejections_(2 * contracts.option_count()) {
  changes_.reserve(contracts.option_count());
  keys_.reserve(contracts.option_count());
  sorted_.reserve(contracts.option_count());
  entries_.reserve(contracts.option_count());
}

// What the quotes should be

OrderState::Quote Quoter::Target(const Situation& situation,
                                 InstrumentId option, Side side,
                                 double half_spread) const {
  const OptionPrice& price = situation.prices[option - std::size_t{1}];
  if (!situation.limits.Allows(side, price)) return {};
  const std::int64_t position = situation.orders.position(option);
  const std::int64_t room =
      side == Side::kBid ? max_position_ - position : max_position_ + position;
  const std::int64_t qty = std::min(quote_size_, room);
  if (qty <= 0) return {};
  // With a position that gains when the option does, both quotes are lower:
  // selling becomes more likely than buying.
  const double shift =
      std::clamp(skew_ * situation.exposure.delta * price.delta,
                 -half_spread_ / 2, half_spread_ / 2);
  const double centre = price.value - shift;
  const double ticks = side == Side::kBid
                           ? std::floor((centre - half_spread) / kTick)
                           : std::ceil((centre + half_spread) / kTick);
  if (ticks < 1) return {};
  return {.price = Price(static_cast<std::int32_t>(ticks) * kTick),
          .qty = static_cast<Qty>(qty)};
}

std::optional<Quoter::SideChange> Quoter::FindSideChange(
    const Situation& situation, InstrumentId option, Side side,
    OrderState::Quote target, double edge) {
  const OrderState::Quote latest = situation.orders.Latest(option, side);
  Rejection& rejection = rejections_[SlotOf(option, side)];
  if (latest.qty > 0 || target.qty == 0 || target.price != rejection.price)
    rejection.counts = false;

  SideChange change{.quote = target};
  if (latest.qty == 0) {
    if (target.qty == 0) return std::nullopt;
    change.reason = Reason::kEmpty;
    if (rejection.counts) {
      if (situation.now < rejection.until) {
        plan_.next_retry = std::min(plan_.next_retry, rejection.until);
        return std::nullopt;
      }
      change.reason = Reason::kImprovement;
    }
  } else if (target.qty == 0) {
    change.reason = Reason::kNotWanted;
  } else {
    const std::int32_t distance =
        std::abs(latest.price.units() - target.price.units());
    // A quote that loses money must go, however close the new one is.
    if (edge >= 0 && distance < requote_distance_ &&
        2 * latest.qty >= target.qty) {
      return std::nullopt;
    }
    change.reason = Reason::kImprovement;
    change.distance = distance;
  }
  if (edge < 0) change.reason = Reason::kLosesMoney;
  if (!situation.orders.HasRoomForChange(option, side)) return std::nullopt;

  // The old quote and those in flight may still trade. If they and the new one
  // together were too much, the old one has to go first.
  const std::int64_t worst = situation.orders.WorstCase(option, side);
  const std::int64_t qty = change.quote.qty;
  if (qty > 0 &&
      (side == Side::kBid ? worst + qty : qty - worst) > max_position_) {
    if (latest.qty == 0) return std::nullopt;
    change.quote = {};
  }
  return change;
}

void Quoter::FindChanges(const Situation& situation) {
  changes_.clear();
  stuck_loss_ = 0;
  for (std::size_t i = 0; i < situation.prices.size(); ++i) {
    const auto option = static_cast<InstrumentId>(i + 1);
    const double half_spread = HalfSpread(situation, option);
    Change change{.reason = Reason::kImprovement,
                  .entry = {.instrument = option}};
    for (const Side side : kSides) {
      const OrderState::Quote latest = situation.orders.Latest(option, side);
      double edge = 0;
      if (latest.qty > 0) {
        edge = std::min(0.0,
                        EdgeOf(side, latest.price, situation.prices[i].value));
      }
      // At most one side of an option loses money, because the bid is below the
      // ask.
      if (edge < 0) {
        ++plan_.urgent;
        change.edge = edge;
        change.loss = -edge * latest.qty;
      }
      const auto side_change =
          FindSideChange(situation, option, side,
                         Target(situation, option, side, half_spread), edge);
      if (!side_change) {
        if (edge < 0) stuck_loss_ += change.loss;
        continue;
      }
      change.reason = std::min(change.reason, side_change->reason);
      change.distance = std::max(change.distance, side_change->distance);
      if (side == Side::kBid) {
        change.entry.sides |= QuoteEntry::kBidBit;
        change.entry.bid_price = side_change->quote.price;
        change.entry.bid_qty = side_change->quote.qty;
      } else {
        change.entry.sides |= QuoteEntry::kAskBit;
        change.entry.ask_price = side_change->quote.price;
        change.entry.ask_qty = side_change->quote.qty;
      }
    }
    if (change.entry.sides != 0) changes_.push_back(change);
  }
}

// Which of them to send

// By reason, then by edge or distance, then by option. To sort by one number is
// faster than by three.
std::uint64_t Quoter::KeyOf(const Change& change, std::size_t index) {
  if (change.reason == Reason::kLosesMoney) {
    // Of two negative numbers, the lower one has the larger bits. The index
    // takes the place of the last ten, so edges that differ only there count as
    // equal. The first bit is 0.
    return (~std::bit_cast<std::uint64_t>(change.edge) & ~kIndexMask) | index;
  }
  const std::uint64_t nearness = std::numeric_limits<std::uint32_t>::max() -
                                 static_cast<std::uint32_t>(change.distance);
  return std::uint64_t{1} << 63 |
         static_cast<std::uint64_t>(change.reason) << 60 |
         nearness << kIndexBits | index;
}

void Quoter::SortByImportance() {
  keys_.clear();
  for (std::size_t i = 0; i < changes_.size(); ++i)
    keys_.push_back(KeyOf(changes_[i], i));
  std::ranges::sort(keys_);
  sorted_.clear();
  for (const std::uint64_t key : keys_)
    sorted_.push_back(changes_[key & kIndexMask]);
  std::swap(changes_, sorted_);
}

void Quoter::Take(const Situation& situation, std::uint32_t reserve,
                  bool paces) {
  const std::uint32_t available = situation.budget.Available(situation.now);
  const double pace = pace_share_ * situation.budget.limit();
  const std::size_t room = situation.orders.Room();
  entries_.clear();
  for (const Change& change : changes_) {
    const std::size_t messages = entries_.size() / max_entries_;
    // A response makes room, so nobody has to wake up for that.
    if (messages >= room) break;
    // The loop ends before this becomes negative.
    const auto left = static_cast<std::uint32_t>(available - messages);
    if (left <= reserve ||
        (paces && change.reason == Reason::kImprovement && left <= pace)) {
      plan_.needs_messages = true;
      break;
    }
    entries_.push_back(change.entry);
    if (change.reason == Reason::kLosesMoney)
      plan_.urgent_entries = entries_.size();
  }
  plan_.entries = entries_;
}

void Quoter::PlanBatch(const Situation& situation) {
  // After the last one that was sent, so that each gets its turn.
  std::ranges::rotate(
      changes_, std::ranges::find_if(changes_, [this](const Change& change) {
        return change.entry.instrument > last_sent_;
      }));
  Take(situation, 0, /*paces=*/false);
  if (!entries_.empty()) last_sent_ = entries_.back().instrument;
}

bool Quoter::DeletingIsCheaper(const Situation& situation) const {
  double loss = stuck_loss_;
  for (std::size_t i = entries_.size(); i < changes_.size(); ++i)
    loss += changes_[i].loss;
  // The deletion itself counts too.
  const TimeNs back =
      situation.budget.WhenAvailable(situation.now, messages_to_start_ + 1);
  const double seconds =
      static_cast<double>(back - situation.now) / static_cast<double>(kSecond);
  return hit_rate_ * loss > situation.edge_rate * seconds;
}

QuotePlan Quoter::Plan(const Situation& situation) {
  plan_ = {};
  FindChanges(situation);
  const std::uint32_t available = situation.budget.Available(situation.now);
  const std::uint32_t reserve = KeepsAMessage(policy_) ? 1 : 0;
  bool deletes = false;
  if (policy_ == Policy::kBatch) {
    PlanBatch(situation);
  } else if (policy_ == Policy::kDeleteRequote) {
    deletes = plan_.urgent > 0;
    if (!deletes) PlanBatch(situation);
  } else {
    SortByImportance();
    Take(situation, reserve, /*paces=*/true);
    // Whether the messages are enough to replace all quotes that lose money.
    const bool is_enough =
        plan_.urgent <= (std::max(available, reserve) - reserve) * max_entries_;
    if (!is_enough) {
      deletes = policy_ == Policy::kReserveDelete ||
                (policy_ == Policy::kCostBased && DeletingIsCheaper(situation));
    }
  }
  if (deletes) {
    plan_.entries = {};
    plan_.deletes_all = available > 0 && situation.orders.HasRoomToDelete();
    plan_.needs_messages = available == 0;
  }
  for (const QuoteEntry& entry : plan_.entries) ForgetRejection(entry);
  return plan_;
}

QuotePlan Quoter::PlanWide(Situation situation) {
  plan_ = {};
  situation.is_old.fill(true);
  FindChanges(situation);
  SortByImportance();
  // No later run could send what pacing holds back.
  Take(situation, KeepsAMessage(policy_) ? 1 : 0, /*paces=*/false);
  for (const QuoteEntry& entry : plan_.entries) ForgetRejection(entry);
  return plan_;
}

// Rejections

void Quoter::OnRejected(TimeNs now, const OrderState::RejectedSide& rejected) {
  rejections_[SlotOf(rejected.instrument, rejected.side)] = {
      .price = rejected.price, .until = now + retry_delay_, .counts = true};
}

void Quoter::ForgetRejection(const QuoteEntry& entry) {
  if ((entry.sides & QuoteEntry::kBidBit) != 0)
    rejections_[SlotOf(entry.instrument, Side::kBid)].counts = false;
  if ((entry.sides & QuoteEntry::kAskBit) != 0)
    rejections_[SlotOf(entry.instrument, Side::kAsk)].counts = false;
}

void Quoter::OnDisconnected() { std::ranges::fill(rejections_, Rejection{}); }

}  // namespace strikeline
