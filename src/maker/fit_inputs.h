#ifndef STRIKELINE_MAKER_FIT_INPUTS_H_
#define STRIKELINE_MAKER_FIT_INPUTS_H_

#include <cstddef>
#include <optional>
#include <vector>

#include "base/types.h"
#include "book/order_book.h"
#include "maker/own_order_set.h"
#include "pricing/contracts.h"
#include "pricing/svi_fit.h"

namespace strikeline {

// What the prices of other participants say about the volatility.
class FitInputs {
 public:
  // An option counts if both sides have a price and these are at most
  // `max_spread` price units apart.
  FitInputs(const Contracts& contracts, double max_spread);

  // Orders above `settled` do not count, because the exchange may have
  // confirmed them to this program a moment ago without `own` knowing it yet.
  void Read(const OrderBook& book, OwnOrderSet& own, OrderId settled);

  struct Expiry {
    // The future's price according to the options, or 0 if they do not say.
    double future = 0;
    // One for each option out of the money that counts.
    std::vector<SviPoint> points;
    // The highest ID of an order that is not an own one as far as is known, but
    // has not settled. 0: there is none.
    OrderId unsettled = 0;
  };
  // The orders whose prices count.
  [[nodiscard]] const std::vector<OrderId>& used_orders() const {
    return used_orders_;
  }
  [[nodiscard]] const Expiry& expiry(std::size_t expiry) const {
    return expiries_[expiry];
  }

 private:
  struct Best {
    Price bid = {};  // 0: there is none
    Price ask = {};
  };

  [[nodiscard]] std::optional<double> Middle(InstrumentId option) const;
  // The IDs of its options are `first`, `first` + 1, ...
  void ReadExpiry(std::size_t expiry, InstrumentId first);

  Contracts contracts_;
  std::size_t options_per_expiry_;
  double max_spread_;
  std::vector<Best> best_;  // for each option
  std::vector<OrderId> used_orders_;
  std::vector<double> futures_;
  std::vector<Expiry> expiries_;
};

}  // namespace strikeline

#endif  // STRIKELINE_MAKER_FIT_INPUTS_H_
