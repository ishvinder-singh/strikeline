#ifndef STRIKELINE_WORLD_EXCHANGE_OBSERVER_H_
#define STRIKELINE_WORLD_EXCHANGE_OBSERVER_H_

#include <cstddef>
#include <span>

#include "base/time.h"
#include "base/types.h"
#include "exchange/exchange_config.h"
#include "protocol/order_messages.h"

namespace strikeline {

// Sees everything that the exchange is given, just before the exchange gets it.
// So a second implementation can follow, and its book can be compared.
class ExchangeObserver {
 public:
  ExchangeObserver() = default;
  ExchangeObserver(const ExchangeObserver&) = delete;
  ExchangeObserver& operator=(const ExchangeObserver&) = delete;
  virtual ~ExchangeObserver() = default;

  // Requests of traders in the exchange's process
  virtual void OnFutureMove(TimeNs now, Price value) = 0;
  virtual void OnQuotes(TimeNs now, ParticipantId participant,
                        std::span<const QuoteEntry> entries) = 0;
  virtual void OnOrder(TimeNs now, ParticipantId participant,
                       const NewOrder& order) = 0;

  // A whole message of a client, the end of its connection, the release of the
  // first deferred order, and a restart
  virtual void OnMessage(TimeNs now, ParticipantId participant,
                         std::span<const std::byte> message) = 0;
  virtual void OnDisconnected(TimeNs now, ParticipantId participant) = 0;
  virtual void OnRelease(TimeNs now) = 0;
  virtual void OnRestart(TimeNs now) = 0;
};

}  // namespace strikeline

#endif  // STRIKELINE_WORLD_EXCHANGE_OBSERVER_H_
