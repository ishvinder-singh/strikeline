#ifndef STRIKELINE_TESTS_EXCHANGE_FEED_CHECKER_H_
#define STRIKELINE_TESTS_EXCHANGE_FEED_CHECKER_H_

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "base/types.h"
#include "book/order_book.h"
#include "protocol/feed_messages.h"

namespace strikeline {

// Receives the whole feed of one channel without loss, checks what must hold
// for every packet, and rebuilds the book from the packets alone.
class FeedChecker {
 public:
  FeedChecker(Product channel, std::size_t option_count);

  void OnPacket(FeedStream stream, std::span<const std::byte> packet);

  // The exchange has restarted: the next packet must begin a new epoch.
  void OnRestart();

  // The book after the last packet.
  [[nodiscard]] const OrderBook& book() const { return book_; }
  // Line A and line B have sent the same, and no transaction is open.
  void ExpectAtRest() const;

  // The transactions since the last call, as text.
  std::vector<std::vector<std::string>> TakeTransactions();
  std::vector<PacketHeader> TakeHeaders();
  [[nodiscard]] std::uint64_t snapshots() const { return snapshots_; }
  // The sum of all executions.
  [[nodiscard]] std::int64_t executed_qty() const { return executed_qty_; }

 private:
  void OnIncremental(const PacketHeader& header,
                     std::span<const std::byte> packet);
  void OnSnapshot(const PacketHeader& header,
                  std::span<const std::byte> packet);

  Product channel_;
  OrderBook book_;
  OrderBook snapshot_book_;
  std::uint16_t epoch_ = 1;
  std::uint64_t seq_ = 0;
  std::uint64_t snapshot_seq_ = 0;
  std::uint64_t cycle_ = 0;
  std::uint64_t snapshots_ = 0;
  std::int64_t executed_qty_ = 0;
  bool transaction_open_ = false;
  bool cycle_open_ = false;
  std::vector<std::byte> line_a_;  // what line B has not repeated yet
  std::vector<std::vector<std::string>> transactions_;
  std::vector<PacketHeader> headers_;  // of line A
};

}  // namespace strikeline

#endif  // STRIKELINE_TESTS_EXCHANGE_FEED_CHECKER_H_
