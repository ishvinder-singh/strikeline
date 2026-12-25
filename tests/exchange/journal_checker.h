#ifndef STRIKELINE_TESTS_EXCHANGE_JOURNAL_CHECKER_H_
#define STRIKELINE_TESTS_EXCHANGE_JOURNAL_CHECKER_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "base/time.h"
#include "base/types.h"
#include "exchange/exchange.h"
#include "exchange/exchange_config.h"
#include "journal/records.h"

namespace strikeline {

// Rebuilds the quotes of the participants that log on from the journal's
// records alone, as a reader of a journal has to.
class JournalChecker {
 public:
  void OnRecord(TimeNs now, const Record& record);

  // Compares the quotes with those of the exchange.
  void ExpectQuotes(const Exchange& exchange,
                    const ExchangeConfig& config) const;

  // Traded according to the records, by product.
  [[nodiscard]] std::int64_t matched_qty(Product product) const {
    return matched_qty_[product == Product::kFuture ? 0 : 1];
  }
  // The records since the last call, as Describe writes them, without the time
  // and the actor.
  std::vector<std::string> Take();

 private:
  struct Key {
    ParticipantId participant;
    InstrumentId instrument;
    Side side;
    auto operator<=>(const Key&) const = default;
  };
  void DeleteQuotes(ParticipantId participant);

  std::map<Key, QuoteChange> quotes_;
  std::map<ParticipantId, bool> logged_on_;
  std::array<std::int64_t, 2> matched_qty_{};
  std::vector<std::string> records_;
};

}  // namespace strikeline

#endif  // STRIKELINE_TESTS_EXCHANGE_JOURNAL_CHECKER_H_
