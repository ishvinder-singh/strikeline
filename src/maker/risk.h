#ifndef STRIKELINE_MAKER_RISK_H_
#define STRIKELINE_MAKER_RISK_H_

#include <optional>
#include <span>

#include "base/types.h"
#include "maker/order_state.h"
#include "pricing/black76.h"

namespace strikeline {

// How much all positions together gain if the future's price rises by one unit,
// and if every volatility rises by one percentage point.
struct Exposure {
  double delta = 0;
  double vega = 0;
};

// `prices` are those of the options, in the order of their IDs.
[[nodiscard]] Exposure MeasureExposure(const OrderState& orders,
                                       std::span<const OptionPrice> prices);

// Notices when the exposure is too large, until it is well below the limit
// again. In the meantime the market maker only trades to reduce it.
class RiskLimits {
 public:
  RiskLimits(double max_delta, double max_vega)
      : max_delta_(max_delta), max_vega_(max_vega) {}

  void Update(const Exposure& exposure);
  // Whether a trade on this side of an option is welcome.
  [[nodiscard]] bool Allows(Side side, const OptionPrice& option) const;

 private:
  double max_delta_;
  double max_vega_;
  Exposure exposure_;
  bool delta_is_too_large_ = false;
  bool vega_is_too_large_ = false;
};

struct Hedge {
  Side side = Side::kBid;
  Price price = {};
  Qty qty = 0;
};

// The order in the future that brings the delta to 0, if it is outside the
// band. It pays up to one tick more than the best price.
[[nodiscard]] std::optional<Hedge> FindHedge(double delta, double band,
                                             Price best_bid, Price best_ask);

}  // namespace strikeline

#endif  // STRIKELINE_MAKER_RISK_H_
