#ifndef STRIKELINE_EXCHANGE_MATCHING_H_
#define STRIKELINE_EXCHANGE_MATCHING_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "base/types.h"
#include "book/order_book.h"
#include "exchange/exchange_config.h"
#include "exchange/feed_publisher.h"
#include "journal/records.h"
#include "protocol/order_messages.h"

namespace strikeline {

inline constexpr Qty kMaxOrderQty = 10'000;

[[nodiscard]] constexpr bool IsValidPrice(InstrumentId instrument,
                                          Price price) {
  return price.units() > 0 &&
         price.units() % TickOf(ProductOf(instrument)) == 0;
}

[[nodiscard]] constexpr bool IsValidQty(Qty qty) {
  return qty >= 1 && qty <= kMaxOrderQty;
}

// One of the two orders of a trade.
struct TradeParty {
  ParticipantId participant = 0;
  bool is_quote = false;
  Side side = Side::kBid;
  OrderId order_id = 0;
  ClientOrderId client_order_id = 0;
  Qty leaves_qty = 0;
};

struct Trade {
  TradeId id = 0;
  InstrumentId instrument = 0;
  Price price = {};
  Qty qty = 0;
  TradeParty resting = {};
  TradeParty incoming = {};
};

// The two order books and everything that changes them. Every change is also
// added to the feed of its channel; the caller publishes it. Matches, and
// changes of quotes of participants that log on, are added to `journal`; the
// caller fills in the time.
//
// Requests must be valid: known instrument, price on a tick, quantity in range.
class Matching {
 public:
  Matching(const ExchangeConfig& config, FeedPublisher& future_feed,
           FeedPublisher& options_feed, std::vector<Record>& journal);

  // Empties the books and starts the order and trade IDs of a new epoch.
  void Restart(std::uint16_t epoch);

  [[nodiscard]] bool IsKnown(InstrumentId instrument) const {
    return instrument <= option_count_;
  }
  [[nodiscard]] bool CouldTrade(InstrumentId instrument, Side side,
                                Price price) const;
  [[nodiscard]] bool HasRoom(InstrumentId instrument, Side side,
                             Price price) const {
    return BookOf(instrument).HasRoom(instrument, side, price);
  }

  struct Entered {
    OrderId order_id = 0;
    Qty unfilled_qty = 0;  // when the order was done
    std::optional<DoneReason> done =
        std::nullopt;  // none if it was filled or rests
  };
  // Trades the order, and lets the rest of a day order rest; HasRoom must hold
  // for one. trades() then has the trades.
  Entered EnterOrder(ParticipantId participant, const NewOrder& order);

  // Changes the quote of a participant in one option. Returns the status byte.
  std::uint8_t EnterQuote(ParticipantId participant, const QuoteEntry& entry);
  // Returns the number of quote sides deleted.
  std::uint32_t DeleteQuotes(ParticipantId participant);
  // Quotes and orders in both products.
  void DeleteEverything(ParticipantId participant);

  // Replaces both orders of the future maker, half a tick around `value`.
  // trades() then has the trades with orders that the new prices cross.
  void MoveFuture(Price value);

  [[nodiscard]] std::span<const Trade> trades() const { return trades_; }
  [[nodiscard]] OrderId next_order_id() const { return next_order_id_; }
  // The resting quote of a participant, or null.
  [[nodiscard]] const Order* FindQuote(ParticipantId participant,
                                       InstrumentId option, Side side) const;
  [[nodiscard]] const OrderBook& book(Product product) const {
    return product == Product::kFuture ? future_ : options_;
  }

 private:
  // What the book does not say about a resting order.
  struct Owner {
    ParticipantId participant = 0;
    bool is_quote = false;
    ClientOrderId client_order_id = 0;
  };
  struct Incoming {
    InstrumentId instrument = 0;
    Side side = Side::kBid;
    Price price = {};
    OrderId id = 0;
    Owner owner = {};
  };
  struct FutureOrder {
    OrderId id = 0;  // 0: none
    Price price = {};
  };

  // Trades until the price does not allow more or `qty` is used up, and lowers
  // `qty`. Returns false if it met an order of the same participant.
  bool Match(const Incoming& order, Qty& qty);
  void Rest(const Incoming& order, Qty qty);
  void Delete(OrderBook& book, OrderId id);
  void JournalQuote(ParticipantId participant, InstrumentId option, Side side);
  void EnterFuture(Side side, Price price);
  void RestoreFuture();

  // Position in quotes_.
  [[nodiscard]] std::size_t QuoteIndex(ParticipantId participant,
                                       InstrumentId option) const;
  [[nodiscard]] OrderId& QuoteOf(ParticipantId participant, InstrumentId option,
                                 Side side) {
    return quotes_[QuoteIndex(participant, option)][IndexOf(side)];
  }
  [[nodiscard]] bool KeepsPriority(OrderId old_quote, Price price,
                                   Qty qty) const;
  [[nodiscard]] OrderBook& BookOf(InstrumentId instrument) {
    return instrument == kFutureId ? future_ : options_;
  }
  [[nodiscard]] const OrderBook& BookOf(InstrumentId instrument) const {
    return book(ProductOf(instrument));
  }
  [[nodiscard]] FeedPublisher& FeedOf(InstrumentId instrument) {
    return instrument == kFutureId ? future_feed_ : options_feed_;
  }
  [[nodiscard]] Owner& OwnerOf(InstrumentId instrument, OrderBook::Slot slot) {
    return owners_[instrument == kFutureId ? 0 : 1][slot];
  }

  std::size_t option_count_;
  std::size_t participant_count_;
  FeedPublisher& future_feed_;
  FeedPublisher& options_feed_;
  std::vector<Record>& journal_;
  std::array<bool, kMaxParticipants> quotes_are_journaled_{};
  OrderBook future_;
  OrderBook options_;
  std::array<std::vector<Owner>, 2> owners_;  // by slot of each book
  // Order IDs of all quotes, 0 for none: by participant, option and side.
  std::vector<std::array<OrderId, 2>> quotes_;
  std::array<FutureOrder, 2> future_orders_;
  OrderId next_order_id_ = 0;
  TradeId next_trade_id_ = 0;
  std::vector<Trade> trades_;
  std::vector<OrderId> doomed_;  // working memory of DeleteEverything
};

}  // namespace strikeline

#endif  // STRIKELINE_EXCHANGE_MATCHING_H_
