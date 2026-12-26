#ifndef STRIKELINE_PRICING_CONTRACTS_H_
#define STRIKELINE_PRICING_CONTRACTS_H_

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "base/types.h"

namespace strikeline {

inline constexpr std::size_t kMaxExpiries = 4;
inline constexpr std::size_t kMaxStrikes = 63;  // per expiry

enum class OptionType : std::uint8_t { kCall, kPut };

struct OptionContract {
  Price strike = {};
  std::size_t expiry = 0;  // position among the expiries
  OptionType type = OptionType::kCall;
};

// The options of a run. They are European, and each expires into the future.
// Their IDs start at 1 and ascend by expiry, then strike, then call before put.
class Contracts {
 public:
  struct Expiry {
    double years = 0;
    std::int32_t strike_step = 0;  // in price units
  };

  // `strikes` per expiry, an odd number, with `centre` in the middle.
  Contracts(std::span<const Expiry> expiries, std::size_t strikes,
            Price centre);

  [[nodiscard]] std::size_t option_count() const { return options_.size(); }
  [[nodiscard]] const OptionContract& option(InstrumentId id) const {
    return options_[id - 1];
  }
  [[nodiscard]] std::span<const Expiry> expiries() const { return expiries_; }
  [[nodiscard]] std::size_t strikes() const { return strikes_; }  // per expiry
  [[nodiscard]] Price lowest_strike(std::size_t expiry) const;
  [[nodiscard]] Price highest_strike(std::size_t expiry) const;

 private:
  std::vector<Expiry> expiries_;
  std::size_t strikes_;
  std::vector<OptionContract> options_;
};

}  // namespace strikeline

#endif  // STRIKELINE_PRICING_CONTRACTS_H_
