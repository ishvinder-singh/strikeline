#ifndef STRIKELINE_SIM_INVARIANTS_H_
#define STRIKELINE_SIM_INVARIANTS_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "base/fixed_queue.h"
#include "base/time.h"
#include "base/types.h"
#include "exchange/exchange.h"
#include "exchange/exchange_config.h"
#include "journal/records.h"
#include "sim/sim_client.h"
#include "world/exchange_observer.h"

namespace strikeline {

struct Violation {
  // exchange_book: equals the book of a second exchange
  // client_book:   equals the exchange's after the same packet
  // volume:        the feed shows what the exchange has matched
  // message_limit: nobody sends more than allowed in any window
  std::string invariant;
  TimeNs time = 0;
  std::string what;
};

// A second exchange that gets the same requests.
class BookOracle : public ExchangeObserver {
 public:
  // Returns the first difference between the books, or an empty string.
  [[nodiscard]] virtual std::string Compare(const Exchange& exchange) = 0;
};

// Watches what must hold in every run, whatever goes wrong in it. Keeps the
// first violation.
class Invariants {
 public:
  // `oracle` may be null. Its book is compared at the end, and each time that
  // the exchange has handled `comparison_interval` requests.
  Invariants(const ExchangeConfig& config, BookOracle* oracle,
             std::uint64_t comparison_interval);

  void OnRecord(const Record& record);
  // A packet of line A, with the exchange's books as they are then.
  void OnIncrementalPacket(Product channel, std::span<const std::byte> packet,
                           const Exchange& exchange);
  // The exchange has finished a piece of work.
  void OnExchangeIdle(TimeNs now, const Exchange& exchange);
  void OnClientBook(TimeNs now, Product channel,
                    const SimClient::Belief& belief);
  void OnEnd(TimeNs now, const Exchange& exchange);

  [[nodiscard]] const std::optional<Violation>& violation() const {
    return violation_;
  }
  // How often a client's book was compared.
  [[nodiscard]] std::uint64_t digests_checked() const {
    return digests_checked_;
  }

 private:
  // The digest of the exchange's book after a packet.
  struct Expected {
    std::uint16_t epoch = 0;
    std::uint64_t seq = 0;
    std::uint64_t digest = 0;
    bool checked = false;
  };

  void OnRequest(TimeNs now, const RequestHandled& request);
  void CompareBooks(TimeNs now, const Exchange& exchange);
  void Fail(std::string invariant, TimeNs now, std::string what);

  BookOracle* oracle_;
  std::uint64_t comparison_interval_;
  TimeNs throttle_window_;
  std::optional<Violation> violation_;

  std::array<std::vector<Expected>, 2> expected_;  // packet n in slot n % size
  std::uint64_t digests_checked_ = 0;

  std::int64_t matched_qty_ = 0;   // according to the exchange's records
  std::int64_t executed_qty_ = 0;  // according to the feed
  std::uint64_t requests_ = 0;
  std::uint64_t compared_at_ = 0;
  // Times of the accepted requests, at most as many as the limit allows, for
  // each participant that has one.
  std::vector<FixedQueue<TimeNs>> accepted_;
};

}  // namespace strikeline

#endif  // STRIKELINE_SIM_INVARIANTS_H_
