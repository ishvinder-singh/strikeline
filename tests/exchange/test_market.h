#ifndef STRIKELINE_TESTS_EXCHANGE_TEST_MARKET_H_
#define STRIKELINE_TESTS_EXCHANGE_TEST_MARKET_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <string>
#include <vector>

#include "base/time.h"
#include "base/types.h"
#include "exchange/exchange.h"
#include "exchange/exchange_config.h"
#include "exchange/exchange_sink.h"
#include "journal/records.h"
#include "protocol/feed_messages.h"
#include "protocol/order_messages.h"
#include "protocol/stream_decoder.h"
#include "protocol/wire.h"
#include "tests/exchange/feed_checker.h"
#include "tests/exchange/journal_checker.h"

namespace strikeline {

// The participants of SmallExchange.
inline constexpr ParticipantId kAnna = 1;    // logs on, may quote
inline constexpr ParticipantId kBen = 2;     // logs on, may quote
inline constexpr ParticipantId kCarla = 3;   // logs on, may not quote
inline constexpr ParticipantId kQuoter = 4;  // in the process, may quote
inline constexpr ParticipantId kSniper = 5;  // in the process, limited

// Four options, no deferral, and no message limit except for kSniper.
ExchangeConfig SmallExchange();

// An exchange, its clients and the receivers of its feed, joined by a network
// without delay and loss. It checks the feed and the journal after every step.
class TestMarket final : public ExchangeSink {
 public:
  explicit TestMarket(const ExchangeConfig& config = SmallExchange());

  [[nodiscard]] TimeNs now() const { return now_; }
  // Moves the clock. Whatever falls due on the way happens at its time.
  void Advance(TimeNs duration);
  void AdvanceTo(TimeNs time);

  // Clients. A closed connection's number is used again.
  ConnectionId Open();
  ConnectionId LogOn(ParticipantId participant,
                     std::uint32_t last_fill_seq = 0);
  void Disconnect(ConnectionId client);
  // Fills in the header, with the next number of this client.
  template <class Message>
  void Send(ConnectionId client, Message message) {
    message.header = HeaderFor<Message>(Clients(client).next_seq++, ToWire());
    SendBytes(client, AsBytes(message));
  }
  void SendQuotes(ConnectionId client, const std::vector<QuoteEntry>& entries);
  void SendBytes(ConnectionId client, std::span<const std::byte> bytes);
  [[nodiscard]] bool IsOpen(ConnectionId client) const {
    return clients_.at(client).open;
  }
  [[nodiscard]] std::uint32_t next_seq(ConnectionId client) const {
    return clients_.at(client).next_seq;
  }
  // What the client has received since the last call, without heartbeats.
  std::vector<std::string> Take(ConnectionId client);
  // The headers of the same messages.
  std::vector<MessageHeader> TakeHeaders(ConnectionId client);
  [[nodiscard]] int heartbeats(ConnectionId client) const {
    return clients_.at(client).heartbeats;
  }
  // How many more bytes the client's connection takes.
  void SetCapacity(ConnectionId client, std::size_t bytes);
  // Clients that log on send a heartbeat after 1 s of silence unless this is
  // off.
  void set_client_heartbeats(bool on) { client_heartbeats_ = on; }

  // Traders in the exchange's process
  void MoveFuture(std::int32_t value);
  void EnterOrder(ParticipantId participant, const NewOrder& order);
  void EnterQuotes(ParticipantId participant,
                   const std::vector<QuoteEntry>& entries);

  void Restart();
  // Epoch 2 begins, after an exchange in another process. Call it first.
  void Resume(ParticipantId participant, Exchange::KeptState kept);
  void SendSnapshot(Product channel);

  // Resting orders like "1 bid 100x5 #7": instrument, side, price, quantity,
  // order ID. Sorted as in a snapshot.
  [[nodiscard]] std::vector<std::string> Book(Product product) const;
  FeedChecker& feed(Product channel) {
    return channel == Product::kFuture ? future_feed_ : options_feed_;
  }
  [[nodiscard]] const Exchange& exchange() const { return exchange_; }
  // Messages to clients and packets on line A in the sequence in which they
  // left, like "to 0: Ack ..." and "packet on 2".
  std::vector<std::string> TakeEvents();
  std::vector<std::string> TakeRecords() { return journal_.Take(); }

  // ExchangeSink
  std::size_t Send(ConnectionId connection,
                   std::span<const std::byte> bytes) override;
  void Close(ConnectionId connection) override;
  void SendPacket(Product channel, FeedStream stream,
                  std::span<const std::byte> packet) override;
  void Journal(const Record& record) override;

 private:
  struct Client {
    bool open = false;
    bool logged_on = false;
    std::uint32_t next_seq = 1;
    TimeNs last_sent = 0;
    std::size_t capacity = std::numeric_limits<std::size_t>::max();
    StreamDecoder decoder{Sender::kExchange};
    std::vector<std::string> received = {};
    std::vector<MessageHeader> headers = {};
    int heartbeats = 0;
  };

  Client& Clients(ConnectionId client) { return clients_.at(client); }
  [[nodiscard]] std::uint64_t ToWire() const {
    return static_cast<std::uint64_t>(now_);
  }
  // Compares the exchange's books with those that the feed and the journal
  // describe.
  void Check();

  ExchangeConfig config_;
  TimeNs now_ = 0;
  bool client_heartbeats_ = true;
  std::array<Client, kMaxConnections> clients_;
  FeedChecker future_feed_;
  FeedChecker options_feed_;
  JournalChecker journal_;
  std::vector<std::string> events_;
  Exchange exchange_;
};

QuoteEntry Quote(InstrumentId instrument, std::int32_t bid, Qty bid_qty,
                 std::int32_t ask, Qty ask_qty);
QuoteEntry BidOnly(InstrumentId instrument, std::int32_t price, Qty qty);
QuoteEntry AskOnly(InstrumentId instrument, std::int32_t price, Qty qty);

inline constexpr TimeInForce kDay = TimeInForce::kDay;
inline constexpr TimeInForce kIoc = TimeInForce::kImmediateOrCancel;
NewOrder Buy(ClientOrderId id, InstrumentId instrument, std::int32_t price,
             Qty qty, TimeInForce tif = kDay);
NewOrder Sell(ClientOrderId id, InstrumentId instrument, std::int32_t price,
              Qty qty, TimeInForce tif = kDay);

}  // namespace strikeline

#endif  // STRIKELINE_TESTS_EXCHANGE_TEST_MARKET_H_
