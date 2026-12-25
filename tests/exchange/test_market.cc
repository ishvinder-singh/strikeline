#include "tests/exchange/test_market.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "base/time.h"
#include "base/types.h"
#include "book/order_book.h"
#include "exchange/exchange_config.h"
#include "gtest/gtest.h"
#include "journal/records.h"
#include "protocol/feed_messages.h"
#include "protocol/order_messages.h"
#include "protocol/stream_decoder.h"
#include "protocol/wire.h"
#include "tests/exchange/message_dump.h"
#include "tests/protocol/describe.h"
#include "tests/protocol/packet_builder.h"

namespace strikeline {

ExchangeConfig SmallExchange() {
  ExchangeConfig config;
  config.option_count = 4;
  config.participants = {{},
                         {.may_quote = true, .may_log_on = true},
                         {.may_quote = true, .may_log_on = true},
                         {.may_log_on = true},
                         {.may_quote = true},
                         {.message_limit = 2}};
  config.max_fills = 100'000;
  config.max_unsent_bytes = 65'536;  // debug builds clear it slowly
  return config;
}

TestMarket::TestMarket(const ExchangeConfig& config)
    : config_(config),
      future_feed_(Product::kFuture, config.option_count),
      options_feed_(Product::kOptions, config.option_count),
      exchange_(config, now_) {}

void TestMarket::Advance(TimeNs duration) { AdvanceTo(now_ + duration); }

void TestMarket::AdvanceTo(TimeNs time) {
  while (now_ < time) {
    if (client_heartbeats_) {
      for (ConnectionId i = 0; i < clients_.size(); ++i) {
        if (clients_[i].open && clients_[i].logged_on &&
            now_ - clients_[i].last_sent >= kSecond) {
          Send(i, Heartbeat{});
        }
      }
    }
    const TimeNs next = std::min(time, now_ + kSecond);
    for (;;) {
      const TimeNs release = exchange_.NextRelease();
      const TimeNs timer = exchange_.NextTimer();
      if (std::min(release, timer) > next) break;
      now_ = std::max(now_, std::min(release, timer));
      if (release <= timer) {
        exchange_.ReleaseDeferred(now_, *this);
      } else {
        exchange_.OnTimer(now_, *this);
      }
      Check();
    }
    now_ = next;
  }
}

ConnectionId TestMarket::Open() {
  ConnectionId id = 0;
  while (clients_.at(id).open) ++id;
  clients_[id] = {.open = true, .last_sent = now_};
  exchange_.OnConnected(now_, id);
  return id;
}

ConnectionId TestMarket::LogOn(ParticipantId participant,
                               std::uint32_t last_fill_seq) {
  const ConnectionId client = Open();
  Clients(client).logged_on = true;
  Send(client,
       Logon{.participant = participant, .last_fill_seq = last_fill_seq});
  return client;
}

void TestMarket::Disconnect(ConnectionId client) {
  Clients(client).open = false;
  exchange_.OnDisconnected(now_, client, *this);
  Check();
}

void TestMarket::SendQuotes(ConnectionId client,
                            const std::vector<QuoteEntry>& entries) {
  std::vector<std::byte> bytes;
  const std::size_t length =
      sizeof(MassQuote) + entries.size() * sizeof(QuoteEntry);
  AppendBytes(
      bytes,
      MassQuote{.header = HeaderFor<MassQuote>(Clients(client).next_seq++,
                                               ToWire(), length),
                .entry_count = static_cast<std::uint8_t>(entries.size())});
  for (const QuoteEntry& entry : entries) AppendBytes(bytes, entry);
  SendBytes(client, bytes);
}

void TestMarket::SendBytes(ConnectionId client,
                           std::span<const std::byte> bytes) {
  StreamDecoder decoder(Sender::kClient);
  static_cast<void>(decoder.Feed(bytes, [](std::span<const std::byte> message) {
    if (LengthFitsType(message)) DumpOrderMessage(message);
    return true;
  }));
  Clients(client).last_sent = now_;
  exchange_.OnBytes(now_, client, bytes, *this);
  Check();
}

std::vector<std::string> TestMarket::Take(ConnectionId client) {
  Clients(client).headers.clear();
  return std::exchange(Clients(client).received, {});
}

std::vector<MessageHeader> TestMarket::TakeHeaders(ConnectionId client) {
  Clients(client).received.clear();
  return std::exchange(Clients(client).headers, {});
}

void TestMarket::SetCapacity(ConnectionId client, std::size_t bytes) {
  Clients(client).capacity = bytes;
  exchange_.OnWritable(client, *this);
}

void TestMarket::MoveFuture(std::int32_t value) {
  exchange_.OnFutureMove(now_, Price(value), *this);
  Check();
}

void TestMarket::EnterOrder(ParticipantId participant, const NewOrder& order) {
  exchange_.OnOrder(now_, participant, order, *this);
  Check();
}

void TestMarket::EnterQuotes(ParticipantId participant,
                             const std::vector<QuoteEntry>& entries) {
  exchange_.OnQuotes(now_, participant, entries, *this);
  Check();
}

void TestMarket::Restart() {
  exchange_.Restart(now_, *this);
  future_feed_.OnRestart();
  options_feed_.OnRestart();
  journal_.ExpectQuotes(exchange_, config_);
}

void TestMarket::Resume(ParticipantId participant, Exchange::KeptState kept) {
  exchange_.Resume(now_, 2, participant, std::move(kept));
  future_feed_.OnRestart();
  options_feed_.OnRestart();
}

void TestMarket::SendSnapshot(Product channel) {
  exchange_.SendSnapshot(now_, channel, *this);
  Check();
}

std::vector<std::string> TestMarket::Book(Product product) const {
  std::vector<std::string> lines;
  exchange_.book(product).ForEachOrder([&lines](const Order& order) {
    lines.push_back(std::to_string(order.instrument) +
                    (order.side == Side::kBid ? " bid " : " ask ") +
                    std::to_string(order.price.units()) + "x" +
                    std::to_string(order.qty) + " #" +
                    std::to_string(order.id));
  });
  return lines;
}

std::vector<std::string> TestMarket::TakeEvents() {
  return std::exchange(events_, {});
}

std::size_t TestMarket::Send(ConnectionId connection,
                             std::span<const std::byte> bytes) {
  Client& client = Clients(connection);
  EXPECT_TRUE(client.open);
  const std::size_t taken = std::min(bytes.size(), client.capacity);
  client.capacity -= taken;
  const bool intact = client.decoder.Feed(
      bytes.first(taken), [&](std::span<const std::byte> message) {
        EXPECT_TRUE(LengthFitsType(message));
        DumpOrderMessage(message);
        const auto header = Load<MessageHeader>(message);
        if (header.type == MessageType::kServerHeartbeat) {
          ++client.heartbeats;
          return true;
        }
        client.received.push_back(DescribeMessage(message));
        client.headers.push_back(header);
        events_.push_back("to " + std::to_string(connection) + ": " +
                          client.received.back());
        return true;
      });
  EXPECT_TRUE(intact);
  return taken;
}

void TestMarket::Close(ConnectionId connection) {
  EXPECT_TRUE(Clients(connection).open);
  Clients(connection).open = false;
  events_.push_back("close " + std::to_string(connection));
}

void TestMarket::SendPacket(Product channel, FeedStream stream,
                            std::span<const std::byte> packet) {
  EXPECT_EQ(Load<PacketHeader>(packet).send_time_ns, ToWire());
  feed(channel).OnPacket(stream, packet);
  if (stream == FeedStream::kLineA) {
    events_.push_back("packet on " + std::to_string(static_cast<int>(channel)));
  }
}

void TestMarket::Journal(const Record& record) {
  journal_.OnRecord(now_, record);
}

void TestMarket::Check() {
  for (const Product channel : {Product::kFuture, Product::kOptions}) {
    feed(channel).ExpectAtRest();
    EXPECT_EQ(feed(channel).book().Digest(), exchange_.book(channel).Digest());
    EXPECT_EQ(feed(channel).executed_qty(), journal_.matched_qty(channel));
  }
  journal_.ExpectQuotes(exchange_, config_);
}

QuoteEntry Quote(InstrumentId instrument, std::int32_t bid, Qty bid_qty,
                 std::int32_t ask, Qty ask_qty) {
  return {.instrument = instrument,
          .sides = QuoteEntry::kBidBit | QuoteEntry::kAskBit,
          .bid_price = Price(bid),
          .bid_qty = bid_qty,
          .ask_price = Price(ask),
          .ask_qty = ask_qty};
}

QuoteEntry BidOnly(InstrumentId instrument, std::int32_t price, Qty qty) {
  return {.instrument = instrument,
          .sides = QuoteEntry::kBidBit,
          .bid_price = Price(price),
          .bid_qty = qty};
}

QuoteEntry AskOnly(InstrumentId instrument, std::int32_t price, Qty qty) {
  return {.instrument = instrument,
          .sides = QuoteEntry::kAskBit,
          .ask_price = Price(price),
          .ask_qty = qty};
}

NewOrder Buy(ClientOrderId id, InstrumentId instrument, std::int32_t price,
             Qty qty, TimeInForce tif) {
  return {.client_order_id = id,
          .price = Price(price),
          .qty = qty,
          .instrument = instrument,
          .side = Side::kBid,
          .tif = tif};
}

NewOrder Sell(ClientOrderId id, InstrumentId instrument, std::int32_t price,
              Qty qty, TimeInForce tif) {
  NewOrder order = Buy(id, instrument, price, qty, tif);
  order.side = Side::kAsk;
  return order;
}

}  // namespace strikeline
