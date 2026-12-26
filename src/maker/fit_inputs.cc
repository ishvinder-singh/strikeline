#include "maker/fit_inputs.h"

#include <algorithm>
#include <cstddef>
#include <optional>
#include <vector>

#include "base/types.h"
#include "book/order_book.h"
#include "maker/own_order_set.h"
#include "pricing/contracts.h"
#include "pricing/svi_fit.h"

namespace strikeline {
namespace {

// Sorts the values. There must be at least one.
double Median(std::vector<double>& values) {
  std::ranges::sort(values);
  const std::size_t size = values.size();
  return (values[(size - 1) / 2] + values[size / 2]) / 2;
}

}  // namespace

FitInputs::FitInputs(const Contracts& contracts, double max_spread)
    : contracts_(contracts),
      options_per_expiry_(contracts.option_count() /
                          contracts.expiries().size()),
      max_spread_(max_spread),
      best_(contracts.option_count()),
      expiries_(contracts.expiries().size()) {
  used_orders_.reserve(2 * contracts.option_count());
  futures_.reserve(options_per_expiry_ / 2);
  for (Expiry& expiry : expiries_)
    expiry.points.reserve(options_per_expiry_ / 2);
}

void FitInputs::Read(const OrderBook& book, OwnOrderSet& own, OrderId settled) {
  std::ranges::fill(best_, Best{});
  used_orders_.clear();
  for (Expiry& expiry : expiries_) expiry.unsettled = 0;
  book.ForEachOrder([&](const Order& order) {
    if (own.Find(order.id)) return;
    if (order.id > settled) {
      Expiry& expiry = expiries_[contracts_.option(order.instrument).expiry];
      expiry.unsettled = std::max(expiry.unsettled, order.id);
      return;
    }
    // The best price comes first.
    Best& best = best_[order.instrument - std::size_t{1}];
    Price& price = order.side == Side::kBid ? best.bid : best.ask;
    if (price != Price()) return;
    price = order.price;
    used_orders_.push_back(order.id);
  });
  for (std::size_t i = 0; i < expiries_.size(); ++i)
    ReadExpiry(i, static_cast<InstrumentId>(i * options_per_expiry_ + 1));
}

std::optional<double> FitInputs::Middle(InstrumentId option) const {
  const Best& best = best_[option - std::size_t{1}];
  if (best.bid == Price() || best.ask == Price()) return std::nullopt;
  const double bid = best.bid.units();
  const double ask = best.ask.units();
  if (ask - bid > max_spread_) return std::nullopt;
  return (bid + ask) / 2;
}

void FitInputs::ReadExpiry(std::size_t expiry, InstrumentId first) {
  Expiry& result = expiries_[expiry];
  result.future = 0;
  result.points.clear();

  // A call that is bought and a put that is sold at the same strike pay as much
  // at expiry as a future that is bought at this strike.
  futures_.clear();
  for (std::size_t i = 0; i < options_per_expiry_; i += 2) {
    const auto call = static_cast<InstrumentId>(first + i);
    const auto put = static_cast<InstrumentId>(call + 1);
    const auto call_value = Middle(call);
    const auto put_value = Middle(put);
    if (!call_value || !put_value) continue;
    futures_.push_back(contracts_.option(call).strike.units() + *call_value -
                       *put_value);
  }
  if (futures_.empty()) return;
  result.future = Median(futures_);
  if (result.future <= 0) return;

  const double years = contracts_.expiries()[expiry].years;
  for (std::size_t i = 0; i < options_per_expiry_; ++i) {
    const auto id = static_cast<InstrumentId>(first + i);
    const OptionContract& option = contracts_.option(id);
    const double strike = option.strike.units();
    const bool is_out_of_the_money =
        (option.type == OptionType::kCall) == (strike >= result.future);
    if (!is_out_of_the_money) continue;
    const auto value = Middle(id);
    if (!value) continue;
    const auto point =
        MakeSviPoint(option.type, result.future, strike, years, *value);
    if (point) result.points.push_back(*point);
  }
}

}  // namespace strikeline
