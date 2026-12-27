#ifndef STRIKELINE_TESTS_MAKER_PIT_H_
#define STRIKELINE_TESTS_MAKER_PIT_H_

#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "base/time.h"
#include "base/types.h"
#include "exchange/exchange.h"
#include "exchange/exchange_config.h"
#include "exchange/exchange_sink.h"
#include "journal/records.h"
#include "maker/hot_path.h"
#include "maker/path_messages.h"
#include "pricing/contracts.h"
#include "protocol/feed_messages.h"
#include "protocol/order_messages.h"
#include "sim/sim_config.h"

namespace strikeline {

// Six options (three strikes of one expiry), of which two fit into a message,
// so that three messages replace all quotes. At most five messages in 100 ms.
// There are no other traders.
SimConfig SmallPit();

// The market maker's hot path and a real exchange, joined by a network without
// delays that a test can disturb.
class Pit final : public ExchangeSink {
 public:
  explicit Pit(const SimConfig& config = SmallPit());

  // Moves the clock. Whatever falls due on the way happens at its time.
  void Advance(TimeNs duration);
  [[nodiscard]] TimeNs now() const { return now_; }

  // The volatility of the configuration.
  void GiveSurface(TimeNs good_until = kNever);
  void Connect();
  // Loses the bytes that are still held.
  void Disconnect();
  // Surface and connection. Then the market maker quotes.
  void Start();
  // A new process, without a connection.
  void RestartMaker();
  void Kill() { maker_->OnKill(now_, maker_sink_), Deliver(); }

  // Trades and moves
  void MoveFuture(std::int32_t change);
  // Someone trades with whatever rests at the best price.
  void Trade(InstrumentId instrument, Side side, Qty qty);

  // An order of the same trader for one contract, which stays in the book.
  void EnterOrder(InstrumentId instrument, Side side, double price);

  // The network
  bool loses_line_a = false;
  bool holds_line_b = false;  // until ReleaseLineB()
  void ReleaseLineB();
  void LoseFeed(bool on) { loses_line_a = loses_line_b_ = on; }
  // From the next message of this type on, all requests wait. Null: no more.
  void HoldFrom(std::optional<MessageType> type) { held_type_ = type; }
  void HoldRequests() { holds_requests_ = true; }
  void ReleaseRequests();
  // The answers to all requests that wait arrive in one piece. After each of
  // these requests, someone else enters an order.
  bool joins_answers = false;
  // The market maker hears nothing more from the exchange.
  bool loses_responses = false;
  // Whether FitPath has room, and what it has been told.
  bool takes_own_orders = true;
  std::vector<OwnOrders> own_orders;
  int lost_own_orders = 0;
  // The next `count` requests of the type exceed the limit.
  void RejectNext(MessageType type, int count) {
    rejects_ = {.type = type, .count = count};
  }
  // Any message from the exchange, made up by the test.
  template <class Message>
  void Receive(Message message) {
    message.header = HeaderFor<Message>(1, 0);
    const auto bytes = AsBytes(message);
    responses_.emplace_back(bytes.begin(), bytes.end());
    Deliver();
  }

  // A packet of the future's line A, made up by the test.
  void ReceivePacket(std::span<const std::byte> packet) {
    packets_.push_back({.stream = FeedStream::kLineA,
                        .bytes = Bytes(packet.begin(), packet.end())});
    Deliver();
  }

  // What the market maker has sent since the last call, without heartbeats.
  struct Sent {
    TimeNs time = 0;
    MessageType type{};
    bool operator==(const Sent&) const = default;
  };
  std::vector<Sent> TakeSent();
  // How many messages each SendNow() has sent since the last call.
  std::vector<int> TakeBatches() { return std::exchange(batches_, {}); }
  [[nodiscard]] int CountSent(MessageType type) const;

  [[nodiscard]] const HotPath& maker() const { return *maker_; }
  [[nodiscard]] const Exchange& exchange() const { return exchange_; }
  [[nodiscard]] bool is_connected() const { return is_connected_; }
  // The market maker has asked for the end of the connection, but requests are
  // still held.
  [[nodiscard]] bool wants_to_close() const { return wants_to_close_; }
  // The market maker's quotes that rest at the exchange, of 12.
  [[nodiscard]] int resting_quotes() const;
  // What the exchange's trades add up to.
  [[nodiscard]] std::int64_t position(InstrumentId instrument) const {
    const auto found = positions_.find(instrument);
    return found == positions_.end() ? 0 : found->second;
  }
  [[nodiscard]] const std::vector<Record>& records() const { return records_; }

  // ExchangeSink
  std::size_t Send(ConnectionId connection,
                   std::span<const std::byte> bytes) override;
  void Close(ConnectionId connection) override;
  void SendPacket(Product channel, FeedStream stream,
                  std::span<const std::byte> packet) override;
  void Journal(const Record& record) override;

 private:
  using Bytes = std::vector<std::byte>;
  struct Packet {
    FeedStream stream{};
    Bytes bytes;
  };
  struct Rejects {
    MessageType type{};
    int count = 0;
  };
  class MakerSink {
   public:
    explicit MakerSink(Pit& pit) : pit_(pit) {}
    void Send(std::span<const std::byte> message);
    void SendNow() {
      if (pit_.unsent_ == 0) return;
      pit_.batches_.push_back(pit_.unsent_);
      pit_.unsent_ = 0;
    }
    void CloseConnection() { pit_.wants_to_close_ = true; }
    bool SendOwnOrders(const OwnOrders& orders) {
      if (!pit_.takes_own_orders) return false;
      pit_.own_orders.push_back(orders);
      return true;
    }
    void LoseOwnOrders() { ++pit_.lost_own_orders; }
    void Journal(const Record& record) { pit_.records_.push_back(record); }

   private:
    Pit& pit_;
  };

  // Passes on everything that is not held, until nothing is left.
  void Deliver();
  void DeliverRequest(const Bytes& message);

  SimConfig config_;
  Contracts contracts_;
  TimeNs now_ = 0;
  Exchange exchange_;
  std::unique_ptr<HotPath> maker_;  // never null
  MakerSink maker_sink_{*this};

  bool is_connected_ = false;
  bool wants_to_close_ = false;  // the market maker does
  bool loses_line_b_ = false;
  bool holds_requests_ = false;
  std::optional<MessageType> held_type_;
  Rejects rejects_;
  std::deque<Bytes> requests_;
  std::deque<Bytes> responses_;
  std::deque<Packet> packets_;
  std::vector<Packet> held_packets_;  // of line B

  std::vector<Sent> sent_;
  std::vector<int> batches_;
  int unsent_ = 0;  // messages since the last SendNow()
  std::vector<Record> records_;
  std::map<InstrumentId, std::int64_t> positions_;
};

}  // namespace strikeline

#endif  // STRIKELINE_TESTS_MAKER_PIT_H_
