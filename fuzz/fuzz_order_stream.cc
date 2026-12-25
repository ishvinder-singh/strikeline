#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <vector>

#include "base/check.h"
#include "base/time.h"
#include "base/types.h"
#include "book/order_book.h"
#include "exchange/exchange.h"
#include "exchange/exchange_config.h"
#include "exchange/exchange_sink.h"
#include "journal/records.h"
#include "protocol/feed_decoder.h"
#include "protocol/feed_messages.h"
#include "protocol/order_messages.h"
#include "protocol/stream_decoder.h"
#include "protocol/wire.h"

namespace strikeline {
namespace {

constexpr ConnectionId kClient = 0;
constexpr ParticipantId kQuoter = 2;
constexpr ParticipantId kSniper = 3;

// In the place of a piece's size.
enum Event : std::uint8_t {
  kDisconnect = 0,
  kStopOrStartReading = 253,
  kSnipe = 254,  // orders that trade with all quotes of the client
  kPause = 255,
};

// A client that decodes the exchange's answers as strictly as the exchange
// decodes its requests.
class Client final : public ExchangeSink {
 public:
  [[nodiscard]] bool open() const { return open_; }
  [[nodiscard]] bool reading() const { return reading_; }
  void set_reading(bool reading) { reading_ = reading; }
  void Open() {
    open_ = reading_ = true;
    decoder_.Reset();
  }

  std::size_t Send(ConnectionId /*connection*/,
                   std::span<const std::byte> bytes) override {
    SL_CHECK(open_);
    if (!reading_) return 0;
    SL_CHECK(decoder_.Feed(bytes, [](std::span<const std::byte> message) {
      SL_CHECK(LengthFitsType(message));
      return true;
    }));
    return bytes.size();
  }
  void Close(ConnectionId /*connection*/) override { open_ = false; }
  void SendPacket(Product /*channel*/, FeedStream /*stream*/,
                  std::span<const std::byte> packet) override {
    SL_CHECK(CheckPacket(packet) == PacketError::kNone);
  }
  void Journal(const Record& record) override {
    SL_CHECK(record.actor == Actor::kExchange);
  }

 private:
  bool open_ = false;
  bool reading_ = true;
  StreamDecoder decoder_{Sender::kExchange};
};

void CheckNotCrossed(const OrderBook& book, InstrumentId instrument) {
  const auto bid = book.Front(instrument, Side::kBid);
  const auto ask = book.Front(instrument, Side::kAsk);
  SL_CHECK(bid == OrderBook::kNoSlot || ask == OrderBook::kNoSlot ||
           book.order(bid).price < book.order(ask).price);
}

ExchangeConfig SmallConfig() {
  ExchangeConfig config;
  config.option_count = 2;
  config.participants = {
      {},
      {.message_limit = 8, .may_quote = true, .may_log_on = true},
      {.may_quote = true},
      {}};
  config.throttle_window = kMicrosecond;
  config.reject_limit = 5;
  config.deferral = kMicrosecond;
  config.max_resting_orders = 16;
  config.max_deferred_orders = 4;
  config.max_fills = 10'000;
  config.max_unsent_bytes = 512;
  config.heartbeat_interval = 100 * kMillisecond;
  config.snapshot_interval_future = 200 * kMillisecond;
  config.snapshot_interval_options = 300 * kMillisecond;
  return config;
}

}  // namespace
}  // namespace strikeline

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data,
                                      std::size_t size);

// A client that sends any bytes, cut anywhere, does no harm. The input is a
// list of pieces, each after its size in one byte, and of events. A piece
// opens a connection if there is none.
//
// If the first byte of the input is odd, each piece is a message whose length
// and number are corrected. By chance alone, few would pass these checks.
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data,
                                      std::size_t size) {
  using namespace strikeline;  // NOLINT(google-build-using-namespace)
  if (size == 0) return 0;
  const bool correct = data[0] % 2 == 1;
  auto rest = std::as_bytes(std::span(data, size)).subspan(1);

  TimeNs now = 0;
  Exchange exchange(SmallConfig(), now);
  Client client;
  exchange.OnFutureMove(now, Price(1'025), client);
  const QuoteEntry quote{.instrument = 1,
                         .sides = 3,
                         .bid_price = Price(100),
                         .bid_qty = 5,
                         .ask_price = Price(120),
                         .ask_qty = 5};
  std::uint32_t seq = 0;
  while (!rest.empty()) {
    const auto size_or_event = std::to_integer<std::uint8_t>(rest[0]);
    rest = rest.subspan(1);
    now += size_or_event == kPause ? kSecond / 2 : 100;
    while (exchange.NextRelease() <= now) exchange.ReleaseDeferred(now, client);
    while (exchange.NextTimer() <= now) exchange.OnTimer(now, client);
    // Replaces what the client has bought and sold.
    exchange.OnQuotes(now, kQuoter, std::span(&quote, 1), client);

    if (size_or_event == kSnipe) {
      for (InstrumentId option = 1; option <= 2; ++option) {
        NewOrder order{.price = Price(10),
                       .qty = 7,
                       .instrument = option,
                       .side = Side::kAsk,
                       .tif = TimeInForce::kImmediateOrCancel};
        exchange.OnOrder(now, kSniper, order, client);
        order.price = Price(10'000);
        order.side = Side::kBid;
        exchange.OnOrder(now, kSniper, order, client);
      }
    } else if (size_or_event == kStopOrStartReading) {
      client.set_reading(!client.reading());
      if (client.open() && client.reading())
        exchange.OnWritable(kClient, client);
    } else if (size_or_event == kDisconnect) {
      if (client.open()) {
        exchange.OnDisconnected(now, kClient, client);
        client.Close(kClient);
      }
    } else if (size_or_event != kPause) {
      const auto bytes =
          rest.first(std::min<std::size_t>(size_or_event, rest.size()));
      rest = rest.subspan(bytes.size());
      std::vector<std::byte> piece(bytes.begin(), bytes.end());
      if (!client.open()) {
        client.Open();
        exchange.OnConnected(now, kClient);
        seq = 0;
      }
      if (correct && piece.size() >= sizeof(MessageHeader)) {
        auto header = Load<MessageHeader>(piece);
        header.length = static_cast<std::uint16_t>(piece.size());
        header.seq = ++seq;
        std::memcpy(piece.data(), &header, sizeof(header));
      }
      exchange.OnBytes(now, kClient, piece, client);
    }
    CheckNotCrossed(exchange.book(Product::kFuture), kFutureId);
    CheckNotCrossed(exchange.book(Product::kOptions), 1);
    CheckNotCrossed(exchange.book(Product::kOptions), 2);
  }
  if (client.open()) exchange.OnDisconnected(now, kClient, client);
  // Only the orders of the traders in the process are left.
  SL_CHECK(exchange.book(Product::kFuture).order_count() == 2);
  SL_CHECK(exchange.book(Product::kOptions).order_count() <= 2);
  return 0;
}
