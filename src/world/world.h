#ifndef STRIKELINE_WORLD_WORLD_H_
#define STRIKELINE_WORLD_WORLD_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "base/fixed_queue.h"
#include "base/random.h"
#include "base/time.h"
#include "base/types.h"
#include "exchange/exchange.h"
#include "exchange/exchange_config.h"
#include "exchange/exchange_sink.h"
#include "journal/records.h"
#include "pricing/contracts.h"
#include "pricing/vol_surface.h"
#include "protocol/order_messages.h"
#include "world/exchange_observer.h"
#include "world/script.h"
#include "world/world_config.h"

namespace strikeline {

// The future's value lies in the middle between two ticks. The limits leave
// room for a bid, and for prices of options with a spread.
constexpr bool IsFutureValue(std::int64_t value) {
  constexpr std::int64_t kTick = TickOf(Product::kFuture);
  return value % kTick == kTick / 2 && value > kTick &&
         value < std::int64_t{1} << 30;
}

// The exchange and everyone who trades there, apart from the market maker: the
// future's price, the hidden volatility surface, background quoters, ordinary
// takers, and snipers.
//
// It has no clock. The caller calls OnTimer when NextTimer is due, or later if
// the exchange was busy. Work is done in the order of its due times, however
// late, and each source of randomness has its own numbers. So the future, the
// surface, the background quotes and the wishes of the takers do not depend on
// what the market maker does.
class World {
 public:
  // CheckWorldConfig must accept `config`. `observer` may be null.
  World(const WorldConfig& config, WorldScript script, TimeNs now,
        ExchangeObserver* observer = nullptr);

  // Enters the orders of the future maker and the background quoters. Must be
  // called first.
  void Start(TimeNs now, ExchangeSink& sink);
  // The exchange restarts, and the same orders enter again.
  void Restart(TimeNs now, ExchangeSink& sink);

  // Does the work that was due first.
  void OnTimer(TimeNs now, ExchangeSink& sink);
  [[nodiscard]] TimeNs NextTimer() const { return next_.due; }
  // Whether that work is an order. In the simulator, orders take the exchange
  // time, and everything else does not.
  [[nodiscard]] bool next_is_order() const {
    return next_.kind == WorkKind::kTakerOrder ||
           next_.kind == WorkKind::kSniperOrder;
  }

  [[nodiscard]] Exchange& exchange() { return exchange_; }
  [[nodiscard]] const Exchange& exchange() const { return exchange_; }
  [[nodiscard]] const Contracts& contracts() const { return contracts_; }
  [[nodiscard]] Price future() const { return future_; }
  [[nodiscard]] const VolSurface& surface() const { return surface_; }
  [[nodiscard]] double TrueValue(InstrumentId option) const;

 private:
  enum class WorkKind : std::uint8_t {
    kTakerOrder,
    kMove,
    kSurface,
    kQuoter,
    kTaker,
    kSniperOrder
  };
  struct Work {
    TimeNs due = kNever;
    WorkKind kind = WorkKind::kMove;
    std::size_t quoter = 0;
  };
  struct Quoter {
    Random noise{0, 0, 0};
    TimeNs next_refresh = 0;          // regular ones
    TimeNs next_after_move = kNever;  // because the future has moved far
    Price last_future = {};           // at the last refresh
  };
  struct PendingOrder {
    TimeNs due = kNever;
    TraderOrder order;
  };
  struct Target {
    double edge = 0;
    TraderOrder order;
  };

  void EnterFirstOrders(TimeNs now, ExchangeSink& sink);
  void FindNextWork();

  void NextMove(TimeNs now, TimeNs due, ExchangeSink& sink);
  void PublishFuture(TimeNs now, Price value, ExchangeSink& sink);
  void ChangeSurface(TimeNs now, ExchangeSink& sink);
  void Refresh(TimeNs now, std::size_t index, ExchangeSink& sink);

  void NextTaker(TimeNs due);
  void NextScriptedTrade(TimeNs due, const std::vector<ScriptedTrade>& trades);
  // At the best price of the other side, if there is one.
  void PrepareTakerOrder(TimeNs due, TraderOrder order, double max_cost);
  [[nodiscard]] InstrumentId PickOption(double uniform) const;
  void PrepareSniperOrders(TimeNs now);
  void SendOrder(TimeNs now, const TraderOrder& order, ExchangeSink& sink);

  WorldConfig config_;
  WorldScript script_;
  ExchangeObserver* observer_;
  Contracts contracts_;
  Exchange exchange_;

  Price future_;
  VolSurface surface_;
  double surface_level_ = 0;  // the logarithm of its factor, mean-reverting

  Random move_random_;
  Random surface_random_;
  Random taker_random_;
  TimeNs next_move_ = kNever;
  TimeNs next_surface_ = kNever;
  TimeNs next_taker_ = kNever;
  std::size_t moves_done_ = 0;   // of the script
  std::size_t trades_done_ = 0;  // of the script
  std::vector<Quoter> quoters_;
  PendingOrder taker_order_;  // if its time is not kNever
  FixedQueue<PendingOrder> sniper_orders_;
  Work next_;

  std::vector<QuoteEntry> entries_;  // working memory
  std::vector<Target> targets_;      // working memory
};

}  // namespace strikeline

#endif  // STRIKELINE_WORLD_WORLD_H_
