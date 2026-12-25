#include "tests/sim/quoting_client.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <set>
#include <span>
#include <vector>

#include "base/check.h"
#include "base/random.h"
#include "base/time.h"
#include "base/types.h"
#include "book/order_book.h"
#include "pricing/contracts.h"
#include "pricing/vol_surface.h"
#include "protocol/feed_messages.h"
#include "protocol/order_messages.h"
#include "protocol/stream_decoder.h"
#include "protocol/wire.h"
#include "sim/sim_client.h"
#include "sim/sim_config.h"
#include "tests/exchange/message_dump.h"
#include "tests/protocol/packet_builder.h"
#include "tests/sim/feed_listener.h"
#include "world/world_config.h"

namespace strikeline {
namespace {

constexpr std::uint32_t kClientNumbers = 200;  // a component of Random

}  // namespace

QuotingClient::QuotingClient(const SimConfig& config)
    : FeedListener(config),
      contracts_(MakeContracts(config.world)),
      surface_(MakeSurface(config.world)),
      max_entries_(config.world.max_quote_entries),
      random_(static_cast<std::uint64_t>(config.world.seed), kClientNumbers,
              0) {}

template <class Message>
void QuotingClient::Send(TimeNs now, Message message, ClientSink& sink) {
  message.header =
      HeaderFor<Message>(next_seq_++, static_cast<std::uint64_t>(now));
  DumpOrderMessage(AsBytes(message));
  sink.Send(AsBytes(message));
}

void QuotingClient::OnConnected(TimeNs now, ClientSink& sink) {
  ++connections_;
  decoder_.Reset();
  pending_bytes_ = 0;
  next_seq_ = 1;
  Send(now, Logon{.participant = kMaker, .last_fill_seq = last_fill_seq_},
       sink);
}

void QuotingClient::OnDisconnected(TimeNs /*now*/, ClientSink& /*sink*/) {
  logged_on_ = false;
  if (pending_bytes_ > 0) ++cut_messages_;
}

void QuotingClient::OnRestart(TimeNs now) {
  FeedListener::OnRestart(now);
  logged_on_ = false;
  last_fill_seq_ = 0;
  last_future_ = {};
}

void QuotingClient::OnOrderBytes(TimeNs now, std::span<const std::byte> bytes,
                                 ClientSink& sink) {
  pending_bytes_ += bytes.size();
  bool blocked = false;
  SL_CHECK(decoder_.Feed(bytes, [&](std::span<const std::byte> message) {
    SL_CHECK(LengthFitsType(message));
    DumpOrderMessage(message);
    pending_bytes_ -= message.size();
    const auto header = Load<MessageHeader>(message);
    if (header.type == MessageType::kLogonAck) logged_on_ = true;
    if (header.type == MessageType::kFill) last_fill_seq_ = header.seq;
    if (header.type == MessageType::kQuotesDeleted) blocked = true;
    return true;
  }));
  if (blocked) Send(now, ReactivateQuotes{}, sink);
}

void QuotingClient::OnFeedPacket(TimeNs now, Product channel, FeedStream stream,
                                 std::span<const std::byte> packet,
                                 ClientSink& sink) {
  DumpPacket(packet);
  FeedListener::OnFeedPacket(now, channel, stream, packet, sink);
}

void QuotingClient::OnBookReady(TimeNs now, Product channel, ClientSink& sink) {
  if (!logged_on_ || channel != Product::kFuture) return;
  const OrderBook& book = feed(channel).book();
  const OrderBook::Slot bid = book.Front(kFutureId, Side::kBid);
  if (bid == OrderBook::kNoSlot) return;
  const Price future(book.order(bid).price.units() + 25);
  if (future == last_future_) return;
  last_future_ = future;
  const std::int64_t messages = Pick(1, 3);
  for (std::int64_t i = 0; i < messages; ++i) SendSomething(now, sink);
}

void QuotingClient::SendSomething(TimeNs now, ClientSink& sink) {
  const std::int64_t choice = Pick(1, 100);
  if (choice <= 80) {
    SendQuotes(now, sink);
  } else if (choice <= 85) {
    Send(now, DeleteAllQuotes{}, sink);
  } else if (choice <= 90) {
    const std::int64_t volume = Pick(0, 20);
    Send(now,
         SetProtection{.window_ns = 100 * kMillisecond,
                       .volume_limit = static_cast<Qty>(volume)},
         sink);
  } else if (choice <= 91) {
    Send(now, Heartbeat{}, sink);
  } else if (choice <= 99) {
    // In the future or an option, to rest or to trade.
    const bool in_future = Pick(1, 2) == 1;
    const std::int64_t option =
        Pick(1, static_cast<std::int64_t>(contracts_.option_count()));
    const Side side = Pick(0, 1) == 0 ? Side::kBid : Side::kAsk;
    const std::int64_t offset = Pick(-2, 2);
    const std::int64_t qty = Pick(1, 30);
    const std::int64_t tif = Pick(0, 1);
    const auto instrument =
        in_future ? kFutureId : static_cast<InstrumentId>(option);
    const std::int32_t tick = TickOf(ProductOf(instrument));
    const double value =
        in_future ? last_future_.units()
                  : PriceOption(contracts_, contracts_.option(instrument),
                                surface_, last_future_.units())
                        .value;
    const std::int64_t ticks =
        std::lround(value / tick) + offset * (in_future ? 1 : 6);
    Send(now,
         NewOrder{.client_order_id = next_order_id_++,
                  .price = Price(static_cast<std::int32_t>(ticks) * tick),
                  .qty = static_cast<Qty>(qty),
                  .instrument = instrument,
                  .side = side,
                  .tif = TimeInForce{static_cast<std::uint8_t>(tif)}},
         sink);
  } else {
    sink.CloseConnection();
  }
}

void QuotingClient::SendQuotes(TimeNs now, ClientSink& sink) {
  const std::int64_t count = Pick(
      1, std::min<std::int64_t>(max_entries_, static_cast<std::int64_t>(
                                                  contracts_.option_count())));
  std::set<InstrumentId> options;
  for (std::int64_t i = 0; i < count; ++i) {
    options.insert(static_cast<InstrumentId>(
        Pick(1, static_cast<std::int64_t>(contracts_.option_count()))));
  }
  std::vector<std::byte> bytes;
  AppendBytes(
      bytes,
      MassQuote{.header = HeaderFor<MassQuote>(
                    next_seq_++, static_cast<std::uint64_t>(now),
                    sizeof(MassQuote) + options.size() * sizeof(QuoteEntry)),
                .entry_count = static_cast<std::uint8_t>(options.size())});
  for (const InstrumentId option : options) {
    const double value = PriceOption(contracts_, contracts_.option(option),
                                     surface_, last_future_.units())
                             .value;
    const auto middle = static_cast<std::int32_t>(std::lround(value / 10)) * 10;
    const std::int64_t qty = Pick(0, 12);
    AppendBytes(bytes,
                QuoteEntry{.instrument = option,
                           .sides = QuoteEntry::kBidBit | QuoteEntry::kAskBit,
                           .bid_price = Price(middle - 60),
                           .bid_qty = static_cast<Qty>(qty),
                           .ask_price = Price(middle + 60),
                           .ask_qty = static_cast<Qty>(qty)});
  }
  DumpOrderMessage(bytes);
  sink.Send(bytes);
}

}  // namespace strikeline
