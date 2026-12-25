#ifndef STRIKELINE_EXCHANGE_EXCHANGE_H_
#define STRIKELINE_EXCHANGE_EXCHANGE_H_

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "base/fixed_queue.h"
#include "base/time.h"
#include "base/types.h"
#include "book/order_book.h"
#include "exchange/exchange_config.h"
#include "exchange/exchange_sink.h"
#include "exchange/feed_publisher.h"
#include "exchange/matching.h"
#include "exchange/output_queue.h"
#include "exchange/sliding_window.h"
#include "journal/records.h"
#include "protocol/order_messages.h"
#include "protocol/stream_decoder.h"

namespace strikeline {

// The simulated exchange: order entry sessions, limits, matching and the feed.
// docs/protocol.md describes what it does.
//
// It has no clock and does no input or output of its own. `now` must never go
// backwards. Each call is processed completely, and its effects reach the sink
// before it returns: first the responses, then the feed packets. A second logon
// of a participant first ends the old connection, with its feed packets.
class Exchange {
 public:
  // Starts with epoch 1.
  Exchange(const ExchangeConfig& config, TimeNs now);
  Exchange(const Exchange&) = delete;
  Exchange& operator=(const Exchange&) = delete;
  ~Exchange() = default;

  // Connections. `connection` must be below kMaxConnections and not in use.
  void OnConnected(TimeNs now, ConnectionId connection);
  void OnBytes(TimeNs now, ConnectionId connection,
               std::span<const std::byte> bytes, ExchangeSink& sink);
  // The connection can take more bytes again.
  void OnWritable(ConnectionId connection, ExchangeSink& sink);
  // The other side has ended the connection. Calls for a connection that the
  // exchange has closed have no effect.
  void OnDisconnected(TimeNs now, ConnectionId connection, ExchangeSink& sink);

  // Requests of traders inside this process, who get no responses. The message
  // limit and the deferral apply to orders. All entries of one call form one
  // transaction, of any size.
  void OnOrder(TimeNs now, ParticipantId participant, const NewOrder& order,
               ExchangeSink& sink);
  void OnQuotes(TimeNs now, ParticipantId participant,
                std::span<const QuoteEntry> entries, ExchangeSink& sink);
  // The future's new value, in the middle between two ticks.
  void OnFutureMove(TimeNs now, Price value, ExchangeSink& sink);

  // Enters the first deferred order. NextRelease() <= now must hold. Apart from
  // OnTimer, because in the simulator an order takes the exchange time.
  void ReleaseDeferred(TimeNs now, ExchangeSink& sink);
  [[nodiscard]] TimeNs NextRelease() const {
    return deferred_.empty() ? kNever : deferred_.front().release;
  }
  // Does one piece of the other work that is due. Call it again while
  // NextTimer() <= now.
  void OnTimer(TimeNs now, ExchangeSink& sink);
  [[nodiscard]] TimeNs NextTimer() const;
  void SendSnapshot(TimeNs now, Product channel, ExchangeSink& sink);

  // A new epoch: ends all connections and empties the books. Fills, sessions
  // and the numbers of the server's messages go on.
  void Restart(TimeNs now, ExchangeSink& sink);

  // What a participant keeps for the next epoch.
  struct KeptState {
    std::uint32_t session_id = 0;
    std::uint32_t last_seq = 0;  // of the server's messages
    std::vector<Fill> fills;     // since the first epoch
  };
  [[nodiscard]] const KeptState& kept(ParticipantId participant) const {
    return participants_[participant].kept;
  }
  // The next epoch begins in another process than the last one. Must be called
  // before everything else, for one participant after the other.
  void Resume(TimeNs now, std::uint16_t epoch, ParticipantId participant,
              KeptState kept);

  [[nodiscard]] const OrderBook& book(Product product) const {
    return matching_.book(product);
  }
  // The resting quote of a participant, or null.
  [[nodiscard]] const Order* FindQuote(ParticipantId participant,
                                       InstrumentId option, Side side) const {
    return matching_.FindQuote(participant, option, side);
  }
  // The number of the last incremental packet.
  [[nodiscard]] std::uint64_t last_packet(Product channel) const {
    return channel == Product::kFuture ? future_feed_.seq()
                                       : options_feed_.seq();
  }

 private:
  static constexpr std::uint32_t kNobody = 0xffffffff;

  struct Connection {
    explicit Connection(std::size_t max_unsent_bytes)
        : decoder(Sender::kClient), output(max_unsent_bytes) {}

    bool open = false;
    ParticipantId participant = kNobody;  // until the logon
    StreamDecoder decoder;
    std::uint32_t next_seq = 1;  // of the client's messages
    TimeNs last_received = 0;
    TimeNs last_sent = 0;
    OutputQueue output;
    bool overflowed = false;  // must be closed at the end of the request
  };

  struct Participant {
    Participant(const ParticipantConfig& configuration,
                const ExchangeConfig& exchange);

    ParticipantConfig config;
    SlidingWindow window;
    std::uint32_t rejects_in_a_row = 0;
    ClientOrderId last_client_order_id = 0;
    ConnectionId connection = kNobody;
    KeptState kept;

    // Protection counts the quote fills from kept.fills[first_counted].
    std::uint64_t protection_window = 0;
    Qty protection_limit = 0;
    std::size_t first_counted = 0;
    std::int64_t counted_qty = 0;
    bool protection_due = false;
    bool quotes_blocked = false;
  };

  struct DeferredOrder {
    TimeNs release = 0;
    ParticipantId participant = 0;
    std::uint32_t request_seq = 0;
    NewOrder order;
  };

  void StartEpoch(TimeNs now);

  // Requests
  void OnMessage(TimeNs now, ConnectionId connection,
                 std::span<const std::byte> message, ExchangeSink& sink);
  void LogOn(TimeNs now, ConnectionId connection,
             std::span<const std::byte> message, ExchangeSink& sink);
  // Notes for the journal which request is running.
  void SetRequest(TimeNs now, ParticipantId participant,
                  const MessageHeader& header);
  void OnRequest(TimeNs now, ParticipantId participant,
                 std::span<const std::byte> message);
  void OnMassQuote(TimeNs now, ParticipantId participant,
                   std::span<const std::byte> message);
  void OnNewOrder(TimeNs now, ParticipantId participant,
                  std::uint32_t request_seq, const NewOrder& order);
  void OnSetProtection(TimeNs now, ParticipantId participant,
                       const SetProtection& request);
  [[nodiscard]] std::optional<RejectReason> CheckEntries(
      std::span<const QuoteEntry> entries) const;
  [[nodiscard]] std::optional<RejectReason> CheckOrder(
      ParticipantId participant, const NewOrder& order) const;
  void EnterOrder(TimeNs now, ParticipantId participant,
                  std::uint32_t request_seq, const NewOrder& order);

  // Responses
  void ReportTrades(TimeNs now);
  void ReportFill(TimeNs now, const Trade& trade, const TradeParty& party);
  static void CountForProtection(Participant& participant, const Fill& fill);
  static void ResetProtectionCount(Participant& participant);
  // Clears what a participant does not keep for its next connection.
  static void EndSession(Participant& participant);
  template <class Message>
  void Respond(TimeNs now, ParticipantId participant, Message message);
  void RespondReject(TimeNs now, ParticipantId participant,
                     std::uint32_t request_seq, RejectReason reason);
  static void AddOutput(TimeNs now, Connection& connection,
                        std::span<const std::byte> bytes);

  // Ends a request: sends what it caused, then acts on protection and on
  // connections that are too slow.
  void Finish(TimeNs now, ExchangeSink& sink);
  void Flush(ConnectionId connection, ExchangeSink& sink);
  // Hands over the collected journal records and feed messages.
  void Publish(TimeNs now, ExchangeSink& sink);
  void Close(TimeNs now, ConnectionId connection, ExchangeSink& sink);
  void RejectAndClose(TimeNs now, ConnectionId connection,
                      std::uint32_t request_seq, RejectReason reason,
                      ExchangeSink& sink);
  // Forgets the connection and deletes everything of its participant.
  void EndConnection(TimeNs now, ConnectionId connection, ExchangeSink& sink);

  ExchangeConfig config_;
  std::uint16_t epoch_ = 1;
  // For the journal: the running request, and what it has caused so far.
  std::optional<RequestHandled> request_;
  std::vector<Record> records_;
  FeedPublisher future_feed_;
  FeedPublisher options_feed_;
  Matching matching_;
  std::vector<Participant> participants_;
  std::vector<Connection> connections_;
  FixedQueue<DeferredOrder> deferred_;
};

}  // namespace strikeline

#endif  // STRIKELINE_EXCHANGE_EXCHANGE_H_
