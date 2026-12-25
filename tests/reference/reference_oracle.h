#ifndef STRIKELINE_TESTS_REFERENCE_REFERENCE_ORACLE_H_
#define STRIKELINE_TESTS_REFERENCE_REFERENCE_ORACLE_H_

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>

#include "base/time.h"
#include "base/types.h"
#include "exchange/exchange.h"
#include "exchange/exchange_config.h"
#include "protocol/order_messages.h"
#include "sim/invariants.h"
#include "tests/reference/reference_exchange.h"

namespace strikeline {

// Lets the reference exchange follow a simulation.
class ReferenceOracle final : public BookOracle {
 public:
  explicit ReferenceOracle(const ExchangeConfig& config) : exchange_(config) {}

  void OnFutureMove(TimeNs now, Price value) override;
  void OnQuotes(TimeNs now, ParticipantId participant,
                std::span<const QuoteEntry> entries) override;
  void OnOrder(TimeNs now, ParticipantId participant,
               const NewOrder& order) override;
  void OnMessage(TimeNs now, ParticipantId participant,
                 std::span<const std::byte> message) override;
  void OnDisconnected(TimeNs now, ParticipantId participant) override;
  void OnRelease(TimeNs now) override;
  void OnRestart(TimeNs now) override;
  [[nodiscard]] std::string Compare(const Exchange& exchange) override;

  [[nodiscard]] std::uint64_t comparisons() const { return comparisons_; }

 private:
  ReferenceExchange exchange_;
  std::uint64_t comparisons_ = 0;
};

}  // namespace strikeline

#endif  // STRIKELINE_TESTS_REFERENCE_REFERENCE_ORACLE_H_
