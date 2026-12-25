#ifndef STRIKELINE_TESTS_REFERENCE_REFERENCE_BOOK_H_
#define STRIKELINE_TESTS_REFERENCE_REFERENCE_BOOK_H_

#include <cstddef>
#include <cstdint>
#include <list>
#include <map>
#include <optional>
#include <vector>

#include "base/types.h"
#include "book/order_book.h"

namespace strikeline {

// The same contract as OrderBook, written with the containers that make it
// obvious. It shares only the types of the interface with OrderBook.
class ReferenceBook {
 public:
  ReferenceBook(InstrumentId first, std::size_t instrument_count,
                std::size_t max_orders)
      : first_(first),
        last_(static_cast<InstrumentId>(first + instrument_count - 1)),
        max_orders_(max_orders) {}

  BookError Add(const Order& order) {
    if (order.instrument < first_ || order.instrument > last_)
      return Count(BookError::kUnknownInstrument);
    if (order.qty <= 0) return Count(BookError::kBadQuantity);
    if (places_.contains(order.id)) return Count(BookError::kRepeatedId);
    if (places_.size() == max_orders_) return Count(BookError::kTooManyOrders);
    Levels& levels = sides_[{order.instrument, order.side}];
    const std::int64_t rank = RankOf(order.side, order.price);
    if (!levels.contains(rank) && levels.size() == kMaxLevels)
      return Count(BookError::kTooManyLevels);
    levels[rank].push_back(order);
    places_[order.id] = {order.instrument, order.side, rank};
    return BookError::kNone;
  }

  BookError Reduce(OrderId id, Qty new_qty) {
    const auto open = OpenQty(id);
    if (!open) return Count(BookError::kUnknownId);
    if (new_qty <= 0 || new_qty > *open) return Count(BookError::kBadQuantity);
    SetQty(id, new_qty);
    return BookError::kNone;
  }

  BookError Execute(OrderId id, Qty qty) {
    const auto open = OpenQty(id);
    if (!open) return Count(BookError::kUnknownId);
    if (qty <= 0 || qty > *open) return Count(BookError::kBadQuantity);
    SetQty(id, *open - qty);
    return BookError::kNone;
  }

  BookError Delete(OrderId id) {
    if (!OpenQty(id)) return Count(BookError::kUnknownId);
    SetQty(id, 0);
    return BookError::kNone;
  }

  void Clear() {
    sides_.clear();
    places_.clear();
  }

  // Best price first, oldest first.
  [[nodiscard]] std::vector<Order> Orders(InstrumentId instrument,
                                          Side side) const {
    std::vector<Order> orders;
    const auto found = sides_.find({instrument, side});
    if (found == sides_.end()) return orders;
    for (const auto& [rank, level] : found->second)
      orders.insert(orders.end(), level.begin(), level.end());
    return orders;
  }

  [[nodiscard]] std::uint64_t errors(BookError error) const {
    const auto found = errors_.find(error);
    return found == errors_.end() ? 0 : found->second;
  }

 private:
  using Levels = std::map<std::int64_t, std::list<Order>>;  // by rank
  struct SideKey {
    InstrumentId instrument;
    Side side;
    friend auto operator<=>(const SideKey&, const SideKey&) = default;
  };
  struct Place {
    InstrumentId instrument;
    Side side;
    std::int64_t rank;
  };

  // Lower is better.
  static std::int64_t RankOf(Side side, Price price) {
    const std::int64_t units = price.units();
    return side == Side::kBid ? -units : units;
  }

  std::optional<Qty> OpenQty(OrderId id) {
    if (!places_.contains(id)) return std::nullopt;
    for (const Order& order : LevelOf(id))
      if (order.id == id) return order.qty;
    return std::nullopt;
  }

  void SetQty(OrderId id, Qty qty) {
    std::list<Order>& level = LevelOf(id);
    for (Order& order : level)
      if (order.id == id) order.qty = qty;
    if (qty > 0) return;
    level.remove_if([id](const Order& order) { return order.id == id; });
    const Place place = places_[id];
    if (level.empty()) sides_[{place.instrument, place.side}].erase(place.rank);
    places_.erase(id);
  }

  std::list<Order>& LevelOf(OrderId id) {
    const Place place = places_[id];
    return sides_[{place.instrument, place.side}][place.rank];
  }

  BookError Count(BookError error) {
    ++errors_[error];
    return error;
  }

  InstrumentId first_;
  InstrumentId last_;
  std::size_t max_orders_;
  std::map<SideKey, Levels> sides_;
  std::map<OrderId, Place> places_;
  std::map<BookError, std::uint64_t> errors_;
};

}  // namespace strikeline

#endif  // STRIKELINE_TESTS_REFERENCE_REFERENCE_BOOK_H_
