#ifndef STRIKELINE_BOOK_ORDER_BOOK_H_
#define STRIKELINE_BOOK_ORDER_BOOK_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "base/types.h"
#include "book/order_index.h"

namespace strikeline {

inline constexpr std::size_t kMaxRestingOrders = 16'384;
inline constexpr std::size_t kMaxLevels = 64;  // per instrument and side

struct Order {
  OrderId id = 0;
  InstrumentId instrument = 0;
  Side side = Side::kBid;
  Price price = {};
  Qty qty = 0;  // still open

  friend bool operator==(const Order&, const Order&) = default;
};

// All open quantity at one price.
struct Level {
  Price price = {};
  std::int64_t qty = 0;
  std::uint32_t first = OrderIndex::kNone;  // the oldest order
  std::uint32_t last = OrderIndex::kNone;
};

enum class BookError : std::uint8_t {
  kNone,
  kUnknownInstrument,
  kRepeatedId,
  kUnknownId,
  kBadQuantity,
  kTooManyOrders,
  kTooManyLevels,
};
inline constexpr std::size_t kBookErrorCount = 7;

// The resting orders of one product, in price and time priority. The exchange
// and the receivers of its feed use the same class.
//
// An operation that makes no sense, such as an unknown ID, is counted and
// leaves the book unchanged. Nothing allocates after construction.
class OrderBook {
 public:
  // Identifies a resting order until it is gone. Slots lie in [0, max_orders),
  // so a user can keep its own data about orders in an array.
  using Slot = std::uint32_t;
  static constexpr Slot kNoSlot = OrderIndex::kNone;

  // For the instruments first, first + 1, ..., first + instrument_count - 1.
  OrderBook(InstrumentId first, std::size_t instrument_count,
            std::size_t max_orders = kMaxRestingOrders);

  // The order goes behind all others at its price.
  BookError Add(const Order& order);
  // Lowers the open quantity; the order keeps its place.
  BookError Reduce(OrderId id, Qty new_qty);
  // An order whose open quantity reaches 0 is gone.
  BookError Execute(OrderId id, Qty qty);
  BookError Delete(OrderId id);
  void Clear();

  [[nodiscard]] Slot Find(OrderId id) const { return index_.Find(id); }
  [[nodiscard]] const Order& order(Slot slot) const {
    return nodes_[slot].order;
  }

  // The functions below need an instrument of this book.

  // Best price last, because most changes happen there.
  [[nodiscard]] std::span<const Level> Levels(InstrumentId instrument,
                                              Side side) const;
  // The order that trades next, or kNoSlot.
  [[nodiscard]] Slot Front(InstrumentId instrument, Side side) const;
  // Whether an order with a new ID would find a place.
  [[nodiscard]] bool HasRoom(InstrumentId instrument, Side side,
                             Price price) const;

  // Calls visit(order) by instrument, bid before ask, best price first, oldest
  // first.
  template <class Visit>
  void ForEachOrder(Visit&& visit) const;
  // A hash of all orders in the sequence of ForEachOrder. The feed's snapshots
  // contain it.
  [[nodiscard]] std::uint64_t Digest() const;

  [[nodiscard]] std::size_t order_count() const { return order_count_; }
  // Of all orders since the last Clear(), also those that are gone.
  [[nodiscard]] OrderId highest_id() const { return highest_id_; }
  [[nodiscard]] std::size_t max_orders() const { return nodes_.size(); }
  [[nodiscard]] std::uint64_t errors(BookError error) const {
    return errors_[static_cast<std::size_t>(error)];
  }

 private:
  struct Node {
    Order order;
    Slot older = kNoSlot;
    Slot newer = kNoSlot;  // in a free node: the next free node
  };
  struct Ladder {
    std::size_t count = 0;
    std::array<Level, kMaxLevels> levels;
  };

  [[nodiscard]] bool Knows(InstrumentId instrument) const;
  [[nodiscard]] std::size_t LadderIndex(InstrumentId instrument,
                                        Side side) const;
  // The number of levels up to and including `price`, or up to the place where
  // it belongs.
  static std::size_t CountUpTo(const Ladder& ladder, Side side, Price price);
  static bool HasLevel(const Ladder& ladder, std::size_t count, Price price);
  BookError Count(BookError error);
  void FormFreeList();
  // Takes `qty` from an order, and the order from the book at 0.
  void Take(Slot slot, Qty qty);

  InstrumentId first_;
  std::vector<Ladder> ladders_;  // two per instrument, the bid first
  std::vector<Node> nodes_;
  Slot free_ = kNoSlot;
  std::size_t order_count_ = 0;
  OrderId highest_id_ = 0;
  OrderIndex index_;
  std::array<std::uint64_t, kBookErrorCount> errors_{};
};

template <class Visit>
void OrderBook::ForEachOrder(Visit&& visit) const {
  for (const Ladder& ladder : ladders_) {
    for (std::size_t i = ladder.count; i > 0; --i) {
      for (Slot slot = ladder.levels[i - 1].first; slot != kNoSlot;
           slot = nodes_[slot].newer) {
        visit(nodes_[slot].order);
      }
    }
  }
}

}  // namespace strikeline

#endif  // STRIKELINE_BOOK_ORDER_BOOK_H_
