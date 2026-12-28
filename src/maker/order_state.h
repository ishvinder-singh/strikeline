#ifndef STRIKELINE_MAKER_ORDER_STATE_H_
#define STRIKELINE_MAKER_ORDER_STATE_H_

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "base/fixed_queue.h"
#include "base/types.h"
#include "protocol/order_messages.h"

namespace strikeline {

// What the market maker knows about its quotes, its hedge and its positions.
//
// A quote that has been replaced or deleted still trades until the exchange has
// processed the change. So for each side of an option this keeps the quote that
// the exchange has acknowledged, and the changes in flight in their order. The
// quote that rests at the exchange is always one of these.
class OrderState {
 public:
  static constexpr std::size_t kMaxRequests = 64;  // in flight
  // The last places are for DeleteAllQuotes.
  static constexpr std::size_t kMaxOtherRequests = 60;
  static constexpr std::size_t kMaxQuoteChanges = 4;  // in flight, per side
  static constexpr std::size_t kMaxDeletes = 4;       // in flight

  struct Quote {
    Price price = {};
    Qty qty = 0;  // open; 0: there is no quote
  };
  struct RejectedSide {
    InstrumentId instrument = 0;
    Side side = Side::kBid;
    Price price = {};
  };

  explicit OrderState(std::size_t option_count);

  // Requests. The caller must have checked that there is room.
  [[nodiscard]] std::size_t Room() const {
    return kMaxOtherRequests - std::min(requests_.size(), kMaxOtherRequests);
  }
  [[nodiscard]] bool HasRoomToDelete() const { return deletes_ < kMaxDeletes; }
  [[nodiscard]] bool HasRequestsInFlight() const { return !requests_.empty(); }
  [[nodiscard]] bool HasRoomForChange(InstrumentId option, Side side) const {
    return SideOf(option, side).quote_changes < kMaxQuoteChanges;
  }
  void OnMassQuoteSent(std::uint32_t seq, std::span<const QuoteEntry> entries);
  void OnDeleteAllSent(std::uint32_t seq);
  void OnHedgeSent(std::uint32_t seq, ClientOrderId id, Side side, Qty qty);
  // SetProtection or ReactivateQuotes
  void OnOtherSent(std::uint32_t seq, MessageType type);

  // Responses. Each returns false if the message contradicts the state, which
  // means that this program or the exchange has an error. The state is valid
  // even then.
  [[nodiscard]] bool OnLogonAck(const LogonAck& message);
  // `statuses` has one byte per entry.
  [[nodiscard]] bool OnMassQuoteAck(const MassQuoteAck& message,
                                    std::span<const std::byte> statuses);
  // Both return the type of the request, or null in place of false.
  [[nodiscard]] std::optional<MessageType> OnAck(const Ack& message);
  [[nodiscard]] std::optional<MessageType> OnReject(const Reject& message);
  [[nodiscard]] bool OnOrderAck(const OrderAck& message);
  [[nodiscard]] bool OnOrderDone(const OrderDone& message);
  [[nodiscard]] bool OnFill(const Fill& message);
  [[nodiscard]] bool OnQuotesDeleted(const QuotesDeleted& message);
  void OnDisconnected();

  // Quotes
  [[nodiscard]] Quote Acknowledged(InstrumentId option, Side side) const {
    return SideOf(option, side).acknowledged;
  }
  // After the last change in flight.
  [[nodiscard]] Quote Latest(InstrumentId option, Side side) const;
  // The most that the position could become if everything of this side that may
  // rest or arrive at the exchange traded: long for bids, short for asks.
  [[nodiscard]] std::int64_t WorstCase(InstrumentId option, Side side) const;
  // Whether a quote may rest or arrive at the exchange.
  [[nodiscard]] bool HasQuotes() const;
  // Whether such a quote may rest there with at least this quantity.
  [[nodiscard]] bool MayRest(InstrumentId option, Side side, Price price,
                             Qty open_qty) const;
  [[nodiscard]] std::size_t deletes_in_flight() const { return deletes_; }
  // How many orders the last MassQuoteAck has put into the book. Their IDs
  // follow each other.
  [[nodiscard]] std::uint64_t new_order_count() const {
    return new_order_count_;
  }
  // The sides that the last MassQuoteAck has rejected.
  [[nodiscard]] std::span<const RejectedSide> rejected_sides() const {
    return rejected_;
  }

  // Positions, the future's too
  [[nodiscard]] std::int64_t position(InstrumentId instrument) const {
    return positions_[instrument];
  }
  // False from the end of a connection until all fills that were missed have
  // arrived.
  [[nodiscard]] bool position_is_certain() const {
    return is_logged_on_ && missing_fills_ == 0;
  }
  [[nodiscard]] std::uint32_t last_fill_seq() const { return last_fill_seq_; }
  [[nodiscard]] std::uint64_t repeated_fills() const { return repeated_fills_; }

  // The hedge
  [[nodiscard]] bool hedge_in_flight() const { return hedge_.qty > 0; }
  // Never the same again, because no two sessions have the same number.
  [[nodiscard]] ClientOrderId NextOrderId() {
    return ClientOrderId{session_} << 32 | ++orders_sent_;
  }

 private:
  struct Change {
    std::uint32_t seq = 0;  // of the request
    Quote quote;
  };
  struct QuoteSide {
    Quote acknowledged;
    OrderId order_id = 0;
    std::size_t quote_changes = 0;  // among the changes
    std::size_t change_count = 0;
    std::array<Change, kMaxQuoteChanges + kMaxDeletes> changes;

    void Add(const Change& change);
    void RemoveFirst();
  };
  struct EntrySides {
    InstrumentId instrument = 0;
    std::uint8_t sides = 0;
  };
  struct Request {
    std::uint32_t seq = 0;
    MessageType type{};
    std::size_t entry_count = 0;
    std::array<EntrySides, kMaxQuoteEntries> entries;
  };
  struct Hedge {
    ClientOrderId id = 0;
    Side side = Side::kBid;
    Qty qty = 0;  // open; 0: no hedge is in flight
    bool is_acknowledged = false;
  };

  [[nodiscard]] const QuoteSide& SideOf(InstrumentId option, Side side) const {
    return sides_[IndexOf(option, side)];
  }
  [[nodiscard]] QuoteSide& SideOf(InstrumentId option, Side side) {
    return sides_[IndexOf(option, side)];
  }
  // Whether the exchange may answer this request now. It answers in order.
  [[nodiscard]] bool IsNext(std::uint32_t seq) const {
    return !requests_.empty() && requests_.front().seq == seq;
  }
  // Removes the changes of the first request, and the request.
  void Forget();
  [[nodiscard]] static bool Answer(QuoteSide& side, QuoteStatus status,
                                   OrderId& next_order_id);
  [[nodiscard]] bool TakeFromHedge(const Fill& fill);
  [[nodiscard]] static bool TakeFromQuote(QuoteSide& side, const Fill& fill);

  std::vector<QuoteSide> sides_;
  FixedQueue<Request> requests_{kMaxRequests};
  std::size_t deletes_ = 0;  // among the requests
  std::vector<RejectedSide> rejected_;
  std::uint64_t new_order_count_ = 0;

  std::vector<std::int64_t> positions_;
  bool is_logged_on_ = false;
  std::uint32_t missing_fills_ = 0;
  std::uint32_t last_fill_seq_ = 0;
  std::uint64_t repeated_fills_ = 0;

  Hedge hedge_;
  std::uint32_t session_ = 0;
  std::uint32_t orders_sent_ = 0;
};

}  // namespace strikeline

#endif  // STRIKELINE_MAKER_ORDER_STATE_H_
