#ifndef STRIKELINE_EXCHANGE_EXCHANGE_CONFIG_H_
#define STRIKELINE_EXCHANGE_EXCHANGE_CONFIG_H_

#include <cstddef>
#include <cstdint>
#include <vector>

#include "base/time.h"
#include "base/types.h"
#include "book/order_book.h"

namespace strikeline {

// Position in ExchangeConfig::participants.
using ParticipantId = std::uint32_t;
// A small number that the transport chooses for each open connection.
using ConnectionId = std::uint32_t;

inline constexpr std::size_t kMaxParticipants = 16;
// One more, so that a participant can log on again before its old connection
// has ended.
inline constexpr std::size_t kMaxConnections = kMaxParticipants + 1;

// Participant 0 keeps the future's two sides in the book.
inline constexpr ParticipantId kFutureMaker = 0;
inline constexpr Qty kFutureQty = 100;

struct ParticipantConfig {
  std::uint32_t message_limit = 0;  // requests per window, 0: no limit
  bool may_quote = false;
  bool may_log_on = false;  // others send their requests by function call
};

struct ExchangeConfig {
  std::size_t option_count = 0;
  std::vector<ParticipantConfig> participants;

  TimeNs throttle_window = kSecond;
  std::uint32_t reject_limit = 100;
  std::uint16_t max_quote_entries = 20;
  TimeNs deferral = 0;  // of orders in options that could trade at once

  TimeNs heartbeat_interval = kMillisecond;
  TimeNs snapshot_interval_future = 5 * kMillisecond;  // 0: no snapshots
  TimeNs snapshot_interval_options = 50 * kMillisecond;

  std::size_t max_resting_orders = kMaxRestingOrders;  // per product
  std::size_t max_deferred_orders = 1'024;
  std::size_t max_fills = 1'048'576;         // per participant that logs on
  std::size_t max_unsent_bytes = 1'000'000;  // per connection
};

}  // namespace strikeline

#endif  // STRIKELINE_EXCHANGE_EXCHANGE_CONFIG_H_
