#ifndef STRIKELINE_TESTS_REFERENCE_REFERENCE_EXCHANGE_H_
#define STRIKELINE_TESTS_REFERENCE_REFERENCE_EXCHANGE_H_

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "base/time.h"
#include "base/types.h"
#include "exchange/exchange_config.h"
#include "protocol/feed_messages.h"
#include "protocol/order_messages.h"

namespace strikeline {

// The rules of the exchange in the simplest form: every resting order sits in
// one list in the sequence of arrival, and every question is answered by
// searching the whole list. It shares the configuration and the message types
// with the real exchange, and no other code.
//
// It covers requests of clients that are logged on, and of traders in the
// exchange's process, who get no messages. Results are text, as in
// tests/protocol/describe.h.
class ReferenceExchange {
 public:
  struct Resting {
    OrderId id;
    InstrumentId instrument;
    Side side;
    std::int32_t price;
    Qty qty;
    ParticipantId participant;
    bool is_quote;
    ClientOrderId client_order_id;
  };

  explicit ReferenceExchange(ExchangeConfig config);

  void LogOn(ParticipantId participant);
  void Disconnect(ParticipantId participant);
  void Restart();

  // Requests. They return false if the client was disconnected.
  bool OnQuotes(TimeNs now, ParticipantId participant, std::uint32_t seq,
                const std::vector<QuoteEntry>& entries);
  bool OnOrder(TimeNs now, ParticipantId participant, std::uint32_t seq,
               const NewOrder& order);
  bool OnDeleteAll(TimeNs now, ParticipantId participant, std::uint32_t seq,
                   const DeleteAllQuotes& request);
  bool OnSetProtection(TimeNs now, ParticipantId participant, std::uint32_t seq,
                       const SetProtection& request);
  bool OnReactivate(TimeNs now, ParticipantId participant, std::uint32_t seq,
                    const ReactivateQuotes& request);

  // The exchange's own steps
  void MoveFuture(TimeNs now, std::int32_t value);
  // Everything that is due, each at its own time.
  void ReleaseDeferred(TimeNs now);
  // The first deferred order, late or not.
  void ReleaseFirst(TimeNs now);

  // Sorted as in a snapshot.
  [[nodiscard]] std::vector<Resting> Book(Product product) const;
  // Since the last call.
  std::vector<std::string> TakeMessages(ParticipantId participant);
  std::vector<std::vector<std::string>> TakeTransactions(Product channel);

 private:
  struct Client {
    std::uint32_t rejects = 0;
    // Protection
    std::uint64_t window = 0;
    Qty limit = 0;
    struct QuoteTrade {
      TimeNs time;
      Qty qty;
    };
    std::vector<QuoteTrade> quote_trades;
    bool over_limit = false;
    bool blocked = false;
  };
  struct Waiting {
    TimeNs release = 0;
    ParticipantId participant = 0;
    std::uint32_t seq = 0;
    NewOrder order;
  };

  enum class Limit : std::uint8_t { kPassed, kRejected, kDisconnected };
  Limit CheckLimit(TimeNs now, ParticipantId participant, std::uint32_t seq);
  [[nodiscard]] std::optional<RejectReason> WhyNot(
      const std::vector<QuoteEntry>& entries, ParticipantId participant) const;
  [[nodiscard]] std::optional<RejectReason> WhyNot(
      const NewOrder& order, ParticipantId participant) const;
  void EnterOrder(TimeNs now, ParticipantId participant, std::uint32_t seq,
                  const NewOrder& order);
  // Returns the quantity that is left; `stopped` if it met an own order.
  Qty Trade(TimeNs now, const Resting& incoming, bool& stopped);
  void ReportFill(TimeNs now, const Resting& order, TradeId trade,
                  std::int32_t price, Qty qty, Qty leaves);
  void RestoreFuture(TimeNs now);
  void EnterFutureSide(TimeNs now, Side side, std::int32_t price);
  void ActOnProtection();

  void Rest(const Resting& order);
  void Remove(const Resting& order);
  void SetQty(const Resting& order, Qty qty);  // 0 takes it off the list
  void RemoveAllOf(ParticipantId participant, bool quotes_only);
  [[nodiscard]] std::size_t CountOrders(Product product) const;
  [[nodiscard]] std::optional<Resting> Best(InstrumentId instrument,
                                            Side side) const;
  [[nodiscard]] std::optional<Resting> QuoteOf(ParticipantId participant,
                                               InstrumentId instrument,
                                               Side side) const;
  [[nodiscard]] bool Crosses(InstrumentId instrument, Side side,
                             std::int32_t price) const;
  [[nodiscard]] bool HasRoom(InstrumentId instrument, Side side,
                             std::int32_t price) const;
  [[nodiscard]] static bool IsGood(InstrumentId instrument, std::int32_t price,
                                   Qty qty);

  template <class Message>
  void Tell(ParticipantId participant, Message message);
  template <class Message>
  void Publish(InstrumentId instrument, const Message& message);
  void EndTransaction();

  ExchangeConfig config_;
  std::uint64_t epoch_ = 1;
  OrderId next_order_ = 1;
  TradeId next_trade_ = 1;
  // Those of one instrument are in the sequence of their arrival.
  std::map<InstrumentId, std::vector<Resting>> orders_;
  std::vector<Waiting> waiting_;
  std::map<ParticipantId, Client> clients_;  // only those that are logged on
  // These outlive a connection.
  std::map<ParticipantId, std::vector<TimeNs>> accepted_;
  std::map<ParticipantId, ClientOrderId> last_order_ids_;
  std::map<Side, std::int32_t> future_prices_;

  std::map<ParticipantId, std::vector<std::string>> messages_;
  std::map<Product, std::vector<std::string>> open_transactions_;
  std::map<Product, std::vector<std::vector<std::string>>> transactions_;
};

}  // namespace strikeline

#endif  // STRIKELINE_TESTS_REFERENCE_REFERENCE_EXCHANGE_H_
