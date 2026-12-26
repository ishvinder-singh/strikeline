#include "book/order_book.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>

#include "base/check.h"
#include "base/hash.h"
#include "base/types.h"

namespace strikeline {

OrderBook::OrderBook(InstrumentId first, std::size_t instrument_count,
                     std::size_t max_orders)
    : first_(first),
      ladders_(2 * instrument_count),
      nodes_(max_orders),
      index_(max_orders) {
  FormFreeList();
}

BookError OrderBook::Add(const Order& order) {
  if (!Knows(order.instrument)) return Count(BookError::kUnknownInstrument);
  if (order.qty <= 0) return Count(BookError::kBadQuantity);
  if (index_.Find(order.id) != kNoSlot) return Count(BookError::kRepeatedId);
  if (free_ == kNoSlot) return Count(BookError::kTooManyOrders);

  Ladder& ladder = ladders_[LadderIndex(order.instrument, order.side)];
  std::size_t count = CountUpTo(ladder, order.side, order.price);
  if (!HasLevel(ladder, count, order.price)) {
    if (ladder.count == kMaxLevels) return Count(BookError::kTooManyLevels);
    Level* const levels = ladder.levels.data();
    std::move_backward(levels + count, levels + ladder.count,
                       levels + ladder.count + 1);
    levels[count] = {.price = order.price};
    ++ladder.count;
    ++count;
  }
  Level& level = ladder.levels[count - 1];

  const Slot slot = free_;
  free_ = nodes_[slot].newer;
  nodes_[slot] = {.order = order, .older = level.last, .newer = kNoSlot};
  (level.last == kNoSlot ? level.first : nodes_[level.last].newer) = slot;
  level.last = slot;
  level.qty += order.qty;
  index_.Insert(order.id, slot);
  highest_id_ = std::max(highest_id_, order.id);
  ++order_count_;
  return BookError::kNone;
}

BookError OrderBook::Reduce(OrderId id, Qty new_qty) {
  const Slot slot = index_.Find(id);
  if (slot == kNoSlot) return Count(BookError::kUnknownId);
  const Qty open = nodes_[slot].order.qty;
  if (new_qty <= 0 || new_qty > open) return Count(BookError::kBadQuantity);
  Take(slot, open - new_qty);
  return BookError::kNone;
}

BookError OrderBook::Execute(OrderId id, Qty qty) {
  const Slot slot = index_.Find(id);
  if (slot == kNoSlot) return Count(BookError::kUnknownId);
  if (qty <= 0 || qty > nodes_[slot].order.qty)
    return Count(BookError::kBadQuantity);
  Take(slot, qty);
  return BookError::kNone;
}

BookError OrderBook::Delete(OrderId id) {
  const Slot slot = index_.Find(id);
  if (slot == kNoSlot) return Count(BookError::kUnknownId);
  Take(slot, nodes_[slot].order.qty);
  return BookError::kNone;
}

void OrderBook::Take(Slot slot, Qty qty) {
  Node& node = nodes_[slot];
  Ladder& ladder =
      ladders_[LadderIndex(node.order.instrument, node.order.side)];
  const std::size_t count =
      CountUpTo(ladder, node.order.side, node.order.price);
  Level& level = ladder.levels[count - 1];
  level.qty -= qty;
  node.order.qty -= qty;
  if (node.order.qty > 0) return;

  (node.older == kNoSlot ? level.first : nodes_[node.older].newer) = node.newer;
  (node.newer == kNoSlot ? level.last : nodes_[node.newer].older) = node.older;
  if (level.first == kNoSlot) {
    Level* const levels = ladder.levels.data();
    std::move(levels + count, levels + ladder.count, levels + count - 1);
    --ladder.count;
  }
  index_.Erase(node.order.id);
  node.newer = free_;
  free_ = slot;
  --order_count_;
}

void OrderBook::Clear() {
  for (Ladder& ladder : ladders_) ladder.count = 0;
  index_.Clear();
  order_count_ = 0;
  highest_id_ = 0;
  FormFreeList();
}

void OrderBook::FormFreeList() {
  for (std::size_t i = 0; i < nodes_.size(); ++i)
    nodes_[i].newer = static_cast<Slot>(i + 1);
  nodes_.back().newer = kNoSlot;
  free_ = 0;
}

std::span<const Level> OrderBook::Levels(InstrumentId instrument,
                                         Side side) const {
  const Ladder& ladder = ladders_[LadderIndex(instrument, side)];
  return std::span(ladder.levels).first(ladder.count);
}

OrderBook::Slot OrderBook::Front(InstrumentId instrument, Side side) const {
  const Ladder& ladder = ladders_[LadderIndex(instrument, side)];
  return ladder.count == 0 ? kNoSlot : ladder.levels[ladder.count - 1].first;
}

bool OrderBook::HasRoom(InstrumentId instrument, Side side, Price price) const {
  const Ladder& ladder = ladders_[LadderIndex(instrument, side)];
  return free_ != kNoSlot &&
         (ladder.count < kMaxLevels ||
          HasLevel(ladder, CountUpTo(ladder, side, price), price));
}

std::uint64_t OrderBook::Digest() const {
  Fnv1a hash;
  ForEachOrder([&hash](const Order& order) {
    hash.Add(order.instrument);
    hash.Add(static_cast<std::uint8_t>(order.side));
    hash.Add(order.id);
    hash.Add(order.price.units());
    hash.Add(order.qty);
  });
  return hash.value();
}

bool OrderBook::Knows(InstrumentId instrument) const {
  return instrument >= first_ && instrument - first_ < std::ssize(ladders_) / 2;
}

std::size_t OrderBook::LadderIndex(InstrumentId instrument, Side side) const {
  SL_DCHECK(Knows(instrument));
  return 2 * static_cast<std::size_t>(instrument - first_) + IndexOf(side);
}

std::size_t OrderBook::CountUpTo(const Ladder& ladder, Side side, Price price) {
  std::size_t count = ladder.count;
  while (count > 0 && IsBetter(side, ladder.levels[count - 1].price, price))
    --count;
  return count;
}

bool OrderBook::HasLevel(const Ladder& ladder, std::size_t count, Price price) {
  return count > 0 && ladder.levels[count - 1].price == price;
}

BookError OrderBook::Count(BookError error) {
  ++errors_[static_cast<std::size_t>(error)];
  return error;
}

}  // namespace strikeline
