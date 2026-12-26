#include "sim/maker_invariants.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "base/time.h"
#include "base/types.h"
#include "book/order_book.h"
#include "exchange/exchange.h"
#include "journal/records.h"
#include "maker/fit_inputs.h"
#include "maker/hot_path.h"
#include "maker/maker_config.h"
#include "maker/order_state.h"
#include "protocol/order_messages.h"
#include "protocol/wire.h"
#include "sim/sim_config.h"
#include "world/world.h"
#include "world/world_config.h"

namespace strikeline {
namespace {

// With more moves per second, a policy may spend all its messages for seconds
// and still have many quotes to replace.
constexpr double kManyMoves = 20;

bool IsPrice(Price price) {
  return price.units() > 0 && price.units() % TickOf(Product::kOptions) == 0;
}

// Whether a new order would find another one to trade with.
bool CouldTrade(const OrderBook& book, InstrumentId instrument, Side side,
                Price price) {
  const OrderBook::Slot best = book.Front(instrument, Opposite(side));
  if (best == OrderBook::kNoSlot) return false;
  const Price resting = book.order(best).price;
  return side == Side::kBid ? price >= resting : price <= resting;
}

std::string NameOf(InstrumentId instrument, Side side) {
  return (side == Side::kBid ? "bid of option " : "ask of option ") +
         std::to_string(instrument);
}

}  // namespace

MakerInvariants::MakerInvariants(const SimConfig& config)
    : option_count_(MakeExchangeConfig(config.world).option_count),
      max_entries_(static_cast<std::size_t>(config.world.max_quote_entries)),
      max_position_(config.maker.max_position),
      has_messages_to_spare_(
          static_cast<std::size_t>(config.world.throttle_limit) >=
          2 * ((option_count_ + max_entries_ - 1) / max_entries_)),
      has_many_moves_(config.world.move_rate > kManyMoves),
      has_allowance_(config.maker.jitter_allowance > 0 ||
                     config.delay_jitter == 0),
      has_wrong_prices_(config.maker.vol_source == "fixed"),
      limit_window_(config.world.throttle_window),
      // Hardly any random delay is 20 times as long as their mean.
      largest_delay_(config.delay_tcp + 20 * config.delay_jitter),
      positions_(option_count_ + 1),
      known_positions_(option_count_ + 1) {}

void MakerInvariants::OnRecord(const Record& record) {
  switch (record.type) {
    case RecordType::kMatch:
      OnMatch(record.time, BodyOf<MatchMade>(record));
      break;
    case RecordType::kRequest: {
      const auto request = BodyOf<RequestHandled>(record);
      if (request.participant != kMaker) break;
      must_check_ = true;
      const auto type = MessageType{request.message_type};
      const auto reason = RejectReason{request.reject_reason};
      if (request.reject_reason == 0) {
        if (type == MessageType::kDeleteAllQuotes) all_deleted_ = true;
        if (type == MessageType::kMassQuote) all_deleted_ = false;
      } else if (reason == RejectReason::kThrottled) {
        if (has_allowance_ && record.time > stalled_until_)
          Fail("limit", record.time, "a message was over the limit");
      } else if (reason != RejectReason::kQuotesBlocked) {
        Fail("message", record.time,
             "the exchange rejected a message for reason " +
                 std::to_string(request.reject_reason));
      }
      break;
    }
    case RecordType::kProtectionActed:
      if (BodyOf<ProtectionActed>(record).participant == kMaker)
        protected_until_ = record.time + limit_window_;
      must_check_ = true;
      break;
    case RecordType::kResponseReceived:
      last_received_ = BodyOf<ResponseReceived>(record).seq;
      must_check_ = true;
      break;
    case RecordType::kQuoteChange: {
      const auto change = BodyOf<QuoteChange>(record);
      // A new order has the highest ID. No order leaves 0.
      if (change.participant == kMaker &&
          change.order_id > (own_orders_.empty() ? 0 : own_orders_.back()))
        own_orders_.push_back(change.order_id);
      must_check_ = true;
      break;
    }
    case RecordType::kFitDone:
      doubtful_fits_ = BodyOf<FitDone>(record).doubtful_fits;
      break;
    case RecordType::kRequestSent:
      must_check_ = true;
      break;
    case RecordType::kMakerStateChange:
      is_out_ = BodyOf<MakerStateChange>(record).state ==
                static_cast<std::uint32_t>(MakerState::kOut);
      must_check_ = true;
      break;
    case RecordType::kHedgeSent:
      // Each one takes a message that it would need to come back.
      if (is_out_) hedged_at_ = record.time;
      break;
    case RecordType::kKillSwitch:
      Fail("kill_switch", record.time,
           "it acted for reason " +
               std::to_string(BodyOf<KillSwitch>(record).reason));
      break;
    default:
      break;
  }
}

void MakerInvariants::OnMatch(TimeNs now, const MatchMade& match) {
  const bool rests = match.resting_participant == kMaker;
  if (!rests && match.incoming_participant != kMaker) return;
  must_check_ = true;
  const bool buys = (match.incoming_side == Side::kBid) != rests;
  std::int64_t& position = positions_.at(match.instrument);
  position += buys ? match.qty : -match.qty;
  if (match.instrument != kFutureId && std::abs(position) > max_position_) {
    Fail("max_position", now,
         "the position in option " + std::to_string(match.instrument) + " is " +
             std::to_string(position));
  }
}

// Messages

void MakerInvariants::OnConnected() {
  next_request_ = 1;
  decoder_.Reset();
  last_response_ = 0;
  last_received_ = 0;
}

void MakerInvariants::OnRequest(TimeNs now,
                                std::span<const std::byte> message) {
  std::string error = FindErrorIn(message);
  if (!error.empty()) Fail("message", now, std::move(error));
  ++next_request_;
}

std::string MakerInvariants::FindErrorIn(
    std::span<const std::byte> message) const {
  if (!LengthFitsType(message)) return "a message has the wrong length";
  const auto header = Load<MessageHeader>(message);
  if (header.seq != next_request_) {
    return "a message has the number " + std::to_string(header.seq) + ", not " +
           std::to_string(next_request_);
  }
  if ((header.type == MessageType::kLogon) != (header.seq == 1))
    return "a connection must begin with its only logon";
  if (header.type != MessageType::kMassQuote) return {};
  const std::size_t count = Load<MassQuote>(message).entry_count;
  if (count == 0 || count > max_entries_) return "wrong number of entries";
  std::vector<bool> seen(option_count_ + 1);
  for (std::size_t i = 0; i < count; ++i) {
    const auto entry = Load<QuoteEntry>(
        message.subspan(sizeof(MassQuote) + i * sizeof(QuoteEntry)));
    if (entry.instrument == 0 || entry.instrument > option_count_)
      return "unknown option";
    if (seen[entry.instrument]) return "two entries for one option";
    seen[entry.instrument] = true;
    const bool has_bid = (entry.sides & QuoteEntry::kBidBit) != 0;
    const bool has_ask = (entry.sides & QuoteEntry::kAskBit) != 0;
    if (!has_bid && !has_ask) return "an entry without a side";
    const bool bids = has_bid && entry.bid_qty != 0;
    const bool asks = has_ask && entry.ask_qty != 0;
    if ((bids && !IsPrice(entry.bid_price)) ||
        (asks && !IsPrice(entry.ask_price))) {
      return "a bad price for option " + std::to_string(entry.instrument);
    }
    if (bids && asks && entry.bid_price >= entry.ask_price)
      return "a crossed quote for option " + std::to_string(entry.instrument);
  }
  return {};
}

void MakerInvariants::OnResponse(std::span<const std::byte> bytes) {
  const bool is_readable =
      decoder_.Feed(bytes, [this](std::span<const std::byte> message) {
        const auto header = Load<MessageHeader>(message);
        if (header.type != MessageType::kServerHeartbeat)
          last_response_ = header.seq;
        if (header.type != MessageType::kFill) return true;
        const auto fill = Load<Fill>(message);
        if ((fill.header.flags & kResent) != 0) return true;
        fills_.push_back(
            {.seq = fill.header.seq,
             .instrument = fill.instrument,
             .change = fill.side == Side::kBid ? fill.qty : -fill.qty});
        return true;
      });
  if (!is_readable) Fail("message", 0, "the exchange sent something else");
}

void MakerInvariants::OnRestart() {
  delivered_ = 0;
  std::ranges::fill(known_positions_, 0);
  doubtful_fits_.reset();
  uncounted_fit_.reset();
}

// The state of the market maker

void MakerInvariants::Check(TimeNs now, const HotPath& maker,
                            const Exchange& exchange, bool is_connected) {
  if (!std::exchange(must_check_, false)) return;
  CheckPositions(now, maker);
  if (is_connected) CheckQuotes(now, maker, exchange);
  // Blocked quotes cannot trade, so nobody needs to delete them.
  const OrderState& orders = maker.orders();
  if (maker.keeps_a_message() && maker.state() != MakerState::kBlocked &&
      orders.HasQuotes() && orders.deletes_in_flight() == 0 &&
      maker.budget().Available(now) == 0 && !maker.budget().backs_off(now)) {
    Fail("reserve", now, "no message is left to delete the quotes");
  }
}

void MakerInvariants::CheckPositions(TimeNs now, const HotPath& maker) {
  const OrderState& orders = maker.orders();
  if (!orders.position_is_certain()) return;
  while (delivered_ < fills_.size() &&
         fills_[delivered_].seq <= orders.last_fill_seq()) {
    known_positions_.at(fills_[delivered_].instrument) +=
        fills_[delivered_].change;
    ++delivered_;
  }
  for (std::size_t i = 0; i <= option_count_; ++i) {
    const std::int64_t position = orders.position(static_cast<InstrumentId>(i));
    // Once all fills are delivered, the records must agree too.
    const bool is_wrong =
        position != known_positions_[i] ||
        (delivered_ == fills_.size() && position != positions_[i]);
    if (!is_wrong) continue;
    Fail("position", now,
         "the market maker counts " + std::to_string(position) +
             " of instrument " + std::to_string(i) + ", but it traded " +
             std::to_string(known_positions_[i]) +
             ", with fills on their way " + std::to_string(positions_[i]));
    return;
  }
}

void MakerInvariants::CheckQuotes(TimeNs now, const HotPath& maker,
                                  const Exchange& exchange) {
  const OrderState& orders = maker.orders();
  const bool nothing_is_on_its_way =
      last_received_ == last_response_ && !orders.HasRequestsInFlight();
  for (std::size_t i = 1; i <= option_count_; ++i) {
    const auto option = static_cast<InstrumentId>(i);
    for (const Side side : kSides) {
      const Order* const quote = exchange.FindQuote(kMaker, option, side);
      if (nothing_is_on_its_way) {
        const Qty believed = orders.Acknowledged(option, side).qty;
        const Qty resting = quote == nullptr ? 0 : quote->qty;
        if (believed != resting) {
          Fail("quotes", now,
               "the market maker believes in " + std::to_string(believed) +
                   " contracts of the " + NameOf(option, side) + ", but " +
                   std::to_string(resting) + " rest");
        }
      }
      if (quote == nullptr) continue;
      if (all_deleted_)
        Fail("delete_all", now, "the " + NameOf(option, side) + " still rests");
      const std::int64_t position =
          positions_[i] + (side == Side::kBid ? quote->qty : -quote->qty);
      if (std::abs(position) > max_position_ &&
          std::abs(position) > std::abs(positions_[i])) {
        Fail("max_position", now,
             "a trade with the " + NameOf(option, side) +
                 " would make the position " + std::to_string(position));
      }
      if (!orders.MayRest(option, side, quote->price, quote->qty)) {
        Fail("quotes", now,
             "the market maker does not know that the " + NameOf(option, side) +
                 " rests at " + std::to_string(quote->price.units()));
      }
    }
  }
}

void MakerInvariants::CheckFit(TimeNs now, const FitInputs& inputs) {
  const auto doubtful_fits = std::exchange(doubtful_fits_, std::nullopt);
  if (!doubtful_fits) return;
  if (uncounted_fit_ && *doubtful_fits > uncounted_fit_->doubtful_fits)
    uncounted_fit_.reset();
  const bool used_own_orders =
      std::ranges::any_of(inputs.used_orders(), [this](OrderId id) {
        return std::binary_search(own_orders_.begin(), own_orders_.end(), id);
      });
  if (used_own_orders && !uncounted_fit_)
    uncounted_fit_ = {.time = now, .doubtful_fits = *doubtful_fits};
  // The answer that names these orders, or the end of the connection
  const TimeNs allowed = kSecond + 2 * largest_delay_;
  if (uncounted_fit_ &&
      now - std::max({uncounted_fit_->time, harmed_until_, stalled_until_}) >
          allowed) {
    Fail("own_orders", now,
         "a fit has taken the market maker's orders for those of others");
  }
}

// Recovery

void MakerInvariants::OnHarm(TimeNs until) {
  harmed_until_ = std::max(harmed_until_, until);
  next_look_ = harmed_until_;
}

// All messages of that time arrive at once. In the window that follows, the
// exchange counts more of them than the market maker does.
void MakerInvariants::OnStall(TimeNs until) {
  stalled_until_ =
      std::max(stalled_until_, until + limit_window_ + largest_delay_);
}

void MakerInvariants::CheckRecovery(TimeNs now, TimeNs allowed,
                                    bool books_are_complete,
                                    const HotPath& maker, const World& world) {
  if (now < next_look_) return;
  // In a busy market, a policy may always have some quotes to replace.
  const int percent = has_many_moves_                 ? 60
                      : recovered_at_ > harmed_until_ ? 75
                                                      : 90;
  if (books_are_complete && HasRecovered(now, percent, maker, world)) {
    recovered_at_ = now;
    next_look_ = now + kSecond;
  } else if (now - std::max({recovered_at_, harmed_until_, hedged_at_}) >
             allowed) {
    Fail("recovery", now,
         "the market maker has not quoted for too long, its state is " +
             std::to_string(static_cast<int>(maker.state())));
  }
}

// If the messages suffice, most quotes must rest. They may not suffice if the
// exchange has just deleted all quotes to protect the market maker: to come
// back takes messages from the same window.
bool MakerInvariants::HasRecovered(TimeNs now, int percent,
                                   const HotPath& maker,
                                   const World& world) const {
  if (maker.state() != MakerState::kQuoting) return false;
  if (!has_messages_to_spare_ || now < protected_until_) return true;
  int wanted = 0;
  int resting = 0;
  for (std::size_t i = 1; i <= option_count_; ++i) {
    const auto option = static_cast<InstrumentId>(i);
    for (const Side side : kSides) {
      const OrderState::Quote quote = maker.WantedQuote(option, side);
      if (quote.qty == 0) continue;
      if (world.exchange().FindQuote(kMaker, option, side) != nullptr) {
        ++resting;
      } else if (MayBeRefused(option, side, quote.price, world)) {
        continue;
      }
      ++wanted;
    }
  }
  return 100 * resting >= percent * wanted;
}

bool MakerInvariants::MayBeRefused(InstrumentId option, Side side, Price price,
                                   const World& world) const {
  if (!CouldTrade(world.exchange().book(Product::kOptions), option, side,
                  price)) {
    return false;
  }
  if (has_wrong_prices_) return true;
  const auto own = static_cast<double>(price.units());
  const double value = world.TrueValue(option);
  return side == Side::kBid ? own <= value : own >= value;
}

void MakerInvariants::Fail(std::string invariant, TimeNs now,
                           std::string what) {
  if (violation_) return;
  violation_ = {
      .invariant = std::move(invariant), .time = now, .what = std::move(what)};
}

}  // namespace strikeline
