#include "world/world.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <tuple>
#include <utility>
#include <vector>

#include "base/math_functions.h"
#include "base/random.h"
#include "base/time.h"
#include "base/types.h"
#include "book/order_book.h"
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
namespace {

// Components with random numbers of their own.
constexpr std::uint32_t kMoveNumbers = 1;
constexpr std::uint32_t kSurfaceNumbers = 2;
constexpr std::uint32_t kTakerNumbers = 3;
constexpr std::uint32_t kQuoterNumbers = 4;

constexpr TimeNs kSurfaceInterval = 100 * kMillisecond;
constexpr TimeNs kRefreshInterval = 100 * kMillisecond;
// When in each interval a quoter refreshes.
constexpr std::array<TimeNs, 4> kRefreshPhases = {
    10 * kMillisecond, 60 * kMillisecond, 30 * kMillisecond, 80 * kMillisecond};
// A quoter does not wait for its interval after a move of this size.
constexpr std::int32_t kFarMove = 100;

constexpr double kJumpProbability = 0.03;
constexpr double kJumpFactor = 4;

// Until the next arrival of a Poisson process.
TimeNs DrawInterval(Random& random, double rate) {
  // Longer than any run, and short enough to add it to a time.
  constexpr double kLongest = 1e18;
  const double mean = static_cast<double>(kSecond) / rate;
  return static_cast<TimeNs>(std::min(random.Exponential(mean), kLongest)) + 1;
}

std::int32_t RoundDown(double price, std::int32_t tick) {
  return static_cast<std::int32_t>(std::floor(price / tick)) * tick;
}

std::int32_t RoundUp(double price, std::int32_t tick) {
  return static_cast<std::int32_t>(std::ceil(price / tick)) * tick;
}

}  // namespace

World::World(const WorldConfig& config, WorldScript script, TimeNs now,
             ExchangeObserver* observer)
    : config_(config),
      script_(std::move(script)),
      observer_(observer),
      contracts_(MakeContracts(config)),
      exchange_(MakeExchangeConfig(config), now),
      future_(static_cast<std::int32_t>(config.start_price)),
      surface_(MakeSurface(config)),
      move_random_(static_cast<std::uint64_t>(config.seed), kMoveNumbers, 0),
      surface_random_(static_cast<std::uint64_t>(config.seed), kSurfaceNumbers,
                      0),
      taker_random_(static_cast<std::uint64_t>(config.seed), kTakerNumbers, 0),
      // As many as the snipers send after four moves.
      sniper_orders_(static_cast<std::size_t>(config.snipers) * 4 * 2 *
                     contracts_.option_count()) {
  if (script_.moves) {
    if (!script_.moves->empty()) next_move_ = now + script_.moves->front().time;
  } else if (config.move_rate > 0) {
    next_move_ = now + DrawInterval(move_random_, config.move_rate);
  }
  if (config.surface_sd > 0) next_surface_ = now + kSurfaceInterval;
  if (script_.trades) {
    if (!script_.trades->empty())
      next_taker_ = now + script_.trades->front().time;
  } else if (config.taker_rate > 0) {
    next_taker_ = now + DrawInterval(taker_random_, config.taker_rate);
  }
  for (std::size_t i = 0; i < static_cast<std::size_t>(config.quoters); ++i) {
    quoters_.push_back(
        {.noise = Random(static_cast<std::uint64_t>(config.seed),
                         kQuoterNumbers, static_cast<std::uint32_t>(i)),
         .next_refresh = now + kRefreshPhases[i]});
  }
  entries_.reserve(contracts_.option_count());
  targets_.reserve(2 * contracts_.option_count());
}

void World::Start(TimeNs now, ExchangeSink& sink) {
  EnterFirstOrders(now, sink);
}

void World::Restart(TimeNs now, ExchangeSink& sink) {
  if (observer_ != nullptr) observer_->OnRestart(now);
  exchange_.Restart(now, sink);
  taker_order_.due = kNever;
  sniper_orders_.clear();
  EnterFirstOrders(now, sink);
}

void World::EnterFirstOrders(TimeNs now, ExchangeSink& sink) {
  PublishFuture(now, future_, sink);
  for (std::size_t i = 0; i < quoters_.size(); ++i) Refresh(now, i, sink);
  FindNextWork();
}

void World::OnTimer(TimeNs now, ExchangeSink& sink) {
  const auto [due, kind, quoter] = next_;
  switch (kind) {
    case WorkKind::kTakerOrder: {
      taker_order_.due = kNever;
      SendOrder(now, taker_order_.order, sink);
      break;
    }
    case WorkKind::kMove:
      NextMove(now, due, sink);
      break;
    case WorkKind::kSurface:
      next_surface_ += kSurfaceInterval;
      ChangeSurface(now, sink);
      break;
    case WorkKind::kQuoter:
      if (quoters_[quoter].next_refresh == due)
        quoters_[quoter].next_refresh += kRefreshInterval;
      Refresh(now, quoter, sink);
      break;
    case WorkKind::kTaker:
      if (script_.trades) {
        NextScriptedTrade(due, *script_.trades);
      } else {
        NextTaker(due);
      }
      break;
    case WorkKind::kSniperOrder: {
      const TraderOrder order = sniper_orders_.front().order;
      sniper_orders_.pop_front();
      SendOrder(now, order, sink);
      break;
    }
  }
  FindNextWork();
}

void World::FindNextWork() {
  // If several are due at once, the first one here comes first. A taker's order
  // comes before everything, because it was due when the taker arrived.
  next_ = {};
  const auto consider = [this](TimeNs due, WorkKind kind,
                               std::size_t quoter = 0) {
    if (due < next_.due) next_ = {.due = due, .kind = kind, .quoter = quoter};
  };
  consider(taker_order_.due, WorkKind::kTakerOrder);
  consider(next_move_, WorkKind::kMove);
  consider(next_surface_, WorkKind::kSurface);
  for (std::size_t i = 0; i < quoters_.size(); ++i) {
    consider(std::min(quoters_[i].next_refresh, quoters_[i].next_after_move),
             WorkKind::kQuoter, i);
  }
  consider(next_taker_, WorkKind::kTaker);
  if (!sniper_orders_.empty())
    consider(sniper_orders_.front().due, WorkKind::kSniperOrder);
}

double World::TrueValue(InstrumentId option) const {
  return PriceOption(contracts_, contracts_.option(option), surface_,
                     future_.units())
      .value;
}

// The future and the surface

void World::NextMove(TimeNs now, TimeNs due, ExchangeSink& sink) {
  std::int64_t value = future_.units();
  if (script_.moves) {
    const std::vector<ScriptedMove>& moves = *script_.moves;
    value = moves[moves_done_].value.units();
    ++moves_done_;
    next_move_ = moves_done_ < moves.size() ? due + moves[moves_done_].time -
                                                  moves[moves_done_ - 1].time
                                            : kNever;
  } else {
    const double normal = move_random_.Normal();
    const bool jumps = move_random_.Uniform() < kJumpProbability;
    next_move_ = due + DrawInterval(move_random_, config_.move_rate);
    constexpr std::int32_t kTick = TickOf(Product::kFuture);
    const double size = config_.move_size * (jumps ? kJumpFactor : 1) * normal;
    value += RoundDown(size + kTick / 2.0, kTick);
  }
  if (value == future_.units() || !IsFutureValue(value)) return;

  PublishFuture(now, Price(static_cast<std::int32_t>(value)), sink);
  if (!script_.trades) PrepareSniperOrders(now);
  for (Quoter& quoter : quoters_) {
    if (std::abs(future_.units() - quoter.last_future.units()) >= kFarMove)
      quoter.next_after_move = due;
  }
}

void World::PublishFuture(TimeNs now, Price value, ExchangeSink& sink) {
  sink.Journal(MakeRecord(
      now, Actor::kWorld,
      FutureMove{.old_value = future_,
                 .new_value = value,
                 .packet = exchange_.last_packet(Product::kFuture) + 1}));
  future_ = value;
  if (observer_ != nullptr) observer_->OnFutureMove(now, value);
  exchange_.OnFutureMove(now, value, sink);
}

void World::ChangeSurface(TimeNs now, ExchangeSink& sink) {
  // A mean-reverting process, sampled exactly.
  const double kept = Exp(-Log(2) * static_cast<double>(kSurfaceInterval) /
                          static_cast<double>(config_.surface_half_life));
  surface_level_ = surface_level_ * kept + config_.surface_sd *
                                               std::sqrt(1 - kept * kept) *
                                               surface_random_.Normal();
  surface_.factor = std::clamp(Exp(surface_level_), kLowestSurfaceFactor,
                               kHighestSurfaceFactor);
  sink.Journal(
      MakeRecord(now, Actor::kWorld, SurfaceChange{.factor = surface_.factor}));
}

// Traders

void World::Refresh(TimeNs now, std::size_t index, ExchangeSink& sink) {
  Quoter& quoter = quoters_[index];
  quoter.next_after_move = kNever;
  quoter.last_future = future_;
  constexpr std::int32_t kTick = TickOf(Product::kOptions);
  const auto qty = static_cast<Qty>(config_.quoter_qty);
  entries_.clear();
  for (std::size_t i = 1; i <= contracts_.option_count(); ++i) {
    const auto id = static_cast<InstrumentId>(i);
    const double scale = 1 + config_.quoter_noise * quoter.noise.Normal();
    const double value = PriceOption(contracts_, contracts_.option(id),
                                     surface_, future_.units(), scale)
                             .value;
    const std::int32_t bid =
        RoundDown(value - config_.quoter_half_spread, kTick);
    const std::int32_t ask = RoundUp(value + config_.quoter_half_spread, kTick);
    entries_.push_back({.instrument = id,
                        .sides = QuoteEntry::kBidBit | QuoteEntry::kAskBit,
                        .bid_price = Price(bid),
                        // Quantity 0 leaves the side empty.
                        .bid_qty = bid > 0 ? qty : 0,
                        .ask_price = Price(ask),
                        .ask_qty = qty});
  }
  const auto participant = static_cast<ParticipantId>(kFirstQuoter + index);
  if (observer_ != nullptr) observer_->OnQuotes(now, participant, entries_);
  exchange_.OnQuotes(now, participant, entries_, sink);
}

void World::NextTaker(TimeNs due) {
  // The same draws at every arrival, whatever comes of it.
  const double uniform = taker_random_.Uniform();
  const auto side = taker_random_.Index(2) == 0 ? Side::kBid : Side::kAsk;
  const auto qty =
      static_cast<Qty>(1 + taker_random_.Index(config_.taker_max_qty));
  next_taker_ = due + DrawInterval(taker_random_, config_.taker_rate);
  PrepareTakerOrder(due,
                    {.participant = kTakers,
                     .qty = qty,
                     .instrument = PickOption(uniform),
                     .side = side,
                     .trader = TraderKind::kOrdinary},
                    config_.taker_max_cost);
}

void World::NextScriptedTrade(TimeNs due,
                              const std::vector<ScriptedTrade>& trades) {
  const ScriptedTrade& trade = trades[trades_done_];
  ++trades_done_;
  next_taker_ = trades_done_ < trades.size()
                    ? due + trades[trades_done_].time - trade.time
                    : kNever;
  const auto first_sniper =
      static_cast<ParticipantId>(kFirstQuoter + quoters_.size());
  PrepareTakerOrder(
      due,
      {.participant =
           trade.trader == TraderKind::kSniper ? first_sniper : kTakers,
       .qty = trade.qty,
       .instrument = trade.instrument,
       .side = trade.side,
       .trader = trade.trader},
      std::numeric_limits<double>::infinity());
}

void World::PrepareTakerOrder(TimeNs due, TraderOrder order, double max_cost) {
  const OrderBook& book = exchange_.book(ProductOf(order.instrument));
  const OrderBook::Slot best =
      book.Front(order.instrument, Opposite(order.side));
  if (best == OrderBook::kNoSlot) return;
  order.price = book.order(best).price;
  if (order.instrument != kFutureId) {
    const double loss = order.price.units() - TrueValue(order.instrument);
    if ((order.side == Side::kBid ? loss : -loss) > max_cost) return;
  }
  taker_order_ = {.due = due, .order = order};
}

InstrumentId World::PickOption(double uniform) const {
  // Options near the money are the most popular.
  const auto weight = [this](InstrumentId id) {
    const OptionContract& option = contracts_.option(id);
    const double steps =
        static_cast<double>(option.strike.units() - future_.units()) /
        contracts_.expiries()[option.expiry].strike_step;
    return Exp(-(steps / 8) * (steps / 8));
  };
  const auto count = static_cast<InstrumentId>(contracts_.option_count());
  double total = 0;
  for (InstrumentId id = 1; id <= count; ++id) total += weight(id);
  double left = uniform * total;
  for (InstrumentId id = 1; id < count; ++id) {
    left -= weight(id);
    if (left < 0) return id;
  }
  return count;
}

void World::PrepareSniperOrders(TimeNs now) {
  if (config_.snipers == 0) return;
  targets_.clear();
  for (std::size_t i = 1; i <= contracts_.option_count(); ++i) {
    const auto id = static_cast<InstrumentId>(i);
    for (const Side side : kSides) {
      const Order* const quote = exchange_.FindQuote(kMaker, id, side);
      if (quote == nullptr) continue;
      const double gain = side == Side::kBid
                              ? quote->price.units() - TrueValue(id)
                              : TrueValue(id) - quote->price.units();
      if (gain <= 0) continue;
      targets_.push_back({.edge = gain * quote->qty,
                          .order = {.price = quote->price,
                                    .qty = quote->qty,
                                    .instrument = id,
                                    .side = Opposite(side),
                                    .trader = TraderKind::kSniper}});
    }
  }
  std::ranges::sort(targets_, [](const Target& a, const Target& b) {
    if (a.edge != b.edge) return a.edge > b.edge;
    return std::tie(a.order.instrument, a.order.side) <
           std::tie(b.order.instrument, b.order.side);
  });
  for (std::size_t i = 0; i < static_cast<std::size_t>(config_.snipers); ++i) {
    for (Target& target : targets_) {
      if (sniper_orders_.full()) return;
      target.order.participant =
          static_cast<ParticipantId>(kFirstQuoter + quoters_.size() + i);
      sniper_orders_.push_back(
          {.due = now + config_.sniper_latency, .order = target.order});
    }
  }
}

void World::SendOrder(TimeNs now, const TraderOrder& order,
                      ExchangeSink& sink) {
  sink.Journal(MakeRecord(now, Actor::kWorld, order));
  const NewOrder request{.price = order.price,
                         .qty = order.qty,
                         .instrument = order.instrument,
                         .side = order.side,
                         .tif = TimeInForce::kImmediateOrCancel};
  if (observer_ != nullptr) observer_->OnOrder(now, order.participant, request);
  exchange_.OnOrder(now, order.participant, request, sink);
}

}  // namespace strikeline
