#include "tests/maker/pit.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <utility>
#include <vector>

#include "base/time.h"
#include "base/types.h"
#include "book/order_book.h"
#include "exchange/exchange.h"
#include "exchange/exchange_config.h"
#include "journal/records.h"
#include "maker/hot_path.h"
#include "maker/path_messages.h"
#include "protocol/feed_messages.h"
#include "protocol/order_messages.h"
#include "protocol/wire.h"
#include "sim/sim_config.h"
#include "world/world_config.h"

namespace strikeline {

SimConfig SmallPit() {
  SimConfig config;
  config.world.expiry_days = {30};
  config.world.strike_steps = {5'000};
  config.world.strikes = 3;
  config.world.quoters = 0;
  config.world.snipers = 0;
  config.world.max_quote_entries = 2;
  config.world.throttle_limit = 5;
  config.world.throttle_window = 100 * kMillisecond;
  config.maker.vol_source = "true";
  return config;
}

Pit::Pit(const SimConfig& config)
    : config_(config),
      contracts_(MakeContracts(config.world)),
      exchange_(MakeExchangeConfig(config.world), 0) {
  RestartMaker();
  exchange_.OnFutureMove(
      now_, Price(static_cast<std::int32_t>(config.world.start_price)), *this);
  Deliver();
}

void Pit::RestartMaker() {
  if (is_connected_) Disconnect();
  maker_ = std::make_unique<HotPath>(
      config_.maker, MakeExchangeRules(config_.world), contracts_, now_);
}

void Pit::GiveSurface(TimeNs good_until) {
  SurfaceUpdate update{.surface = MakeSurface(config_.world)};
  update.good_until[0] = good_until;
  maker_->OnSurface(now_, update, maker_sink_);
  Deliver();
}

void Pit::Connect() {
  exchange_.OnConnected(now_, 0);
  is_connected_ = true;
  maker_->OnConnected(now_, maker_sink_);
  Deliver();
}

void Pit::Disconnect() {
  is_connected_ = false;
  wants_to_close_ = false;
  holds_requests_ = false;
  held_type_.reset();
  requests_.clear();
  responses_.clear();
  exchange_.OnDisconnected(now_, 0, *this);
  maker_->OnDisconnected(now_, maker_sink_);
  Deliver();
}

void Pit::Start() {
  GiveSurface();
  Connect();
}

void Pit::Advance(TimeNs duration) {
  const TimeNs end = now_ + duration;
  while (true) {
    const TimeNs next = std::min(exchange_.NextTimer(), maker_->NextTimer());
    if (next > end) break;
    now_ = std::max(now_, next);
    if (exchange_.NextTimer() <= now_) {
      exchange_.OnTimer(now_, *this);
    } else {
      maker_->OnTimer(now_, maker_sink_);
    }
    Deliver();
  }
  now_ = end;
}

void Pit::MoveFuture(std::int32_t change) {
  const OrderBook& book = exchange_.book(Product::kFuture);
  const std::int32_t bid =
      book.order(book.Front(kFutureId, Side::kBid)).price.units();
  const std::int32_t middle = bid + TickOf(Product::kFuture) / 2;
  exchange_.OnFutureMove(now_, Price(middle + change), *this);
  Deliver();
}

void Pit::Trade(InstrumentId instrument, Side side, Qty qty) {
  const Side other = side == Side::kBid ? Side::kAsk : Side::kBid;
  const OrderBook& book = exchange_.book(ProductOf(instrument));
  exchange_.OnOrder(now_, kTakers,
                    {.price = book.order(book.Front(instrument, other)).price,
                     .qty = qty,
                     .instrument = instrument,
                     .side = side,
                     .tif = TimeInForce::kImmediateOrCancel},
                    *this);
  Deliver();
}

void Pit::EnterOrder(InstrumentId instrument, Side side, double price) {
  const std::int32_t tick = TickOf(ProductOf(instrument));
  const auto ticks = static_cast<std::int32_t>(price) / tick;
  exchange_.OnOrder(now_, kTakers,
                    {.price = Price(ticks * tick),
                     .qty = 1,
                     .instrument = instrument,
                     .side = side,
                     .tif = TimeInForce::kDay},
                    *this);
  Deliver();
}

// The network

void Pit::ReleaseLineB() {
  holds_line_b = false;
  for (Packet& packet : held_packets_) packets_.push_back(std::move(packet));
  held_packets_.clear();
  Deliver();
}

void Pit::ReleaseRequests() {
  holds_requests_ = false;
  Deliver();
}

void Pit::Deliver() {
  while (true) {
    EXPECT_EQ(unsent_, 0) << "a message waits for the next event";
    const bool has_request = !requests_.empty() && !holds_requests_;
    if (!packets_.empty()) {
      const Packet packet = std::move(packets_.front());
      packets_.pop_front();
      maker_->OnFeedPacket(now_, packet.stream, packet.bytes, maker_sink_);
    } else if (!responses_.empty() && !(joins_answers && has_request)) {
      Bytes bytes = std::move(responses_.front());
      responses_.pop_front();
      while (joins_answers && !responses_.empty()) {
        bytes.insert(bytes.end(), responses_.front().begin(),
                     responses_.front().end());
        responses_.pop_front();
      }
      maker_->OnOrderBytes(now_, bytes, maker_sink_);
    } else if (has_request) {
      const Bytes message = std::move(requests_.front());
      requests_.pop_front();
      DeliverRequest(message);
      if (joins_answers) {
        exchange_.OnOrder(now_, kTakers,
                          {.price = Price(TickOf(Product::kOptions)),
                           .qty = 1,
                           .instrument = 1,
                           .side = Side::kBid,
                           .tif = TimeInForce::kDay},
                          *this);
      }
    } else if (wants_to_close_ && !holds_requests_) {
      Disconnect();
    } else {
      return;
    }
  }
}

void Pit::DeliverRequest(const Bytes& message) {
  const auto header = Load<MessageHeader>(message);
  if (rejects_.count == 0 || header.type != rejects_.type) {
    exchange_.OnBytes(now_, 0, message, *this);
    return;
  }
  --rejects_.count;
  // The exchange must see every number, and heartbeats have no effect.
  const auto instead = Heartbeat{.header = HeaderFor<Heartbeat>(header.seq, 0)};
  exchange_.OnBytes(now_, 0, AsBytes(instead), *this);
  const auto reject = Reject{.header = HeaderFor<Reject>(1, 0),
                             .request_seq = header.seq,
                             .reason = RejectReason::kThrottled};
  const auto bytes = AsBytes(reject);
  responses_.emplace_back(bytes.begin(), bytes.end());
}

void Pit::MakerSink::Send(std::span<const std::byte> message) {
  const auto header = Load<MessageHeader>(message);
  if (header.type != MessageType::kHeartbeat)
    pit_.sent_.push_back({.time = pit_.now_, .type = header.type});
  if (header.type == pit_.held_type_) pit_.holds_requests_ = true;
  pit_.requests_.emplace_back(message.begin(), message.end());
  ++pit_.unsent_;
}

std::size_t Pit::Send(ConnectionId /*connection*/,
                      std::span<const std::byte> bytes) {
  if (!loses_responses) responses_.emplace_back(bytes.begin(), bytes.end());
  return bytes.size();
}

void Pit::Close(ConnectionId /*connection*/) { wants_to_close_ = true; }

void Pit::SendPacket(Product channel, FeedStream stream,
                     std::span<const std::byte> packet) {
  if (channel != Product::kFuture) return;
  Packet copy{.stream = stream, .bytes = Bytes(packet.begin(), packet.end())};
  if (stream != FeedStream::kLineB) {
    if (!loses_line_a) packets_.push_back(std::move(copy));
  } else if (holds_line_b) {
    held_packets_.push_back(std::move(copy));
  } else if (!loses_line_b_) {
    packets_.push_back(std::move(copy));
  }
}

void Pit::Journal(const Record& record) {
  records_.push_back(record);
  if (record.type != RecordType::kMatch) return;
  const auto match = BodyOf<MatchMade>(record);
  const Qty bought = match.incoming_side == Side::kBid ? match.qty : -match.qty;
  if (match.incoming_participant == kMaker)
    positions_[match.instrument] += bought;
  if (match.resting_participant == kMaker)
    positions_[match.instrument] -= bought;
}

// Results

std::vector<Pit::Sent> Pit::TakeSent() { return std::exchange(sent_, {}); }

int Pit::CountSent(MessageType type) const {
  return static_cast<int>(std::ranges::count(sent_, type, &Sent::type));
}

int Pit::resting_quotes() const {
  int count = 0;
  for (std::size_t i = 1; i <= contracts_.option_count(); ++i) {
    for (const Side side : kSides) {
      if (exchange_.FindQuote(kMaker, static_cast<InstrumentId>(i), side) !=
          nullptr) {
        ++count;
      }
    }
  }
  return count;
}

}  // namespace strikeline
