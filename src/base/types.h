#ifndef STRIKELINE_BASE_TYPES_H_
#define STRIKELINE_BASE_TYPES_H_

#include <array>
#include <compare>
#include <cstddef>
#include <cstdint>

namespace strikeline {

// In price units: 0.01 index points.
class Price {
 public:
  constexpr Price() = default;
  constexpr explicit Price(std::int32_t units) : units_(units) {}

  [[nodiscard]] constexpr std::int32_t units() const { return units_; }

  friend constexpr auto operator<=>(Price, Price) = default;

 private:
  std::int32_t units_ = 0;
};

using Qty = std::int32_t;  // contracts
using OrderId = std::uint64_t;
using TradeId = std::uint64_t;
using ClientOrderId = std::uint64_t;

// 0 is the future, 1 to kMaxOptions are options.
using InstrumentId = std::uint16_t;
inline constexpr InstrumentId kFutureId = 0;
inline constexpr std::size_t kMaxOptions = 512;

// Each product has its own order book and its own feed channel. The values are
// those of the wire formats.
enum class Product : std::uint8_t { kFuture = 1, kOptions = 2 };
inline constexpr std::array<Product, 2> kProducts = {Product::kFuture,
                                                     Product::kOptions};
enum class Side : std::uint8_t { kBid = 0, kAsk = 1 };
inline constexpr std::array<Side, 2> kSides = {Side::kBid, Side::kAsk};

constexpr Product ProductOf(InstrumentId instrument) {
  return instrument == kFutureId ? Product::kFuture : Product::kOptions;
}

constexpr std::int32_t TickOf(Product product) {
  return product == Product::kFuture ? 50 : 10;
}

constexpr std::size_t IndexOf(Product product) {
  return product == Product::kFuture ? 0 : 1;
}

constexpr std::size_t IndexOf(Side side) {
  return static_cast<std::size_t>(side);
}

// Among all options.
constexpr std::size_t IndexOf(InstrumentId option) {
  return option - std::size_t{1};
}

// Among the sides of all options.
constexpr std::size_t IndexOf(InstrumentId option, Side side) {
  return 2 * IndexOf(option) + IndexOf(side);
}

constexpr Side Opposite(Side side) {
  return side == Side::kBid ? Side::kAsk : Side::kBid;
}

// Whether an order on `side` at price `a` trades before one at price `b`.
constexpr bool IsBetter(Side side, Price a, Price b) {
  return side == Side::kBid ? a > b : a < b;
}

// What one contract gains that is bought or sold at `price` and is worth
// `value`.
constexpr double EdgeOf(Side side, Price price, double value) {
  return side == Side::kBid ? value - price.units() : price.units() - value;
}

}  // namespace strikeline

#endif  // STRIKELINE_BASE_TYPES_H_
