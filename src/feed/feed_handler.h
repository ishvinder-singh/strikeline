#ifndef STRIKELINE_FEED_FEED_HANDLER_H_
#define STRIKELINE_FEED_FEED_HANDLER_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "base/time.h"
#include "base/types.h"
#include "book/order_book.h"
#include "protocol/feed_messages.h"

namespace strikeline {

enum class FeedState : std::uint8_t {
  kWaiting,  // no book yet
  kInSync,   // the book has every packet that is known to exist
  kGap,      // at least one packet is missing
};

// What a packet has caused.
struct FeedUpdate {
  // The book is up to date and at the end of a transaction. Users must not look
  // at it at other times: half a transaction can show a price that never was.
  bool book_ready = false;
  bool snapshot_installed = false;
  // Set if a snapshot described the same moment as the book: the digest that
  // the book had. If the snapshot's differs, the snapshot replaces the book.
  std::optional<std::uint64_t> audited_digest = std::nullopt;
};

// Per stream. A heartbeat counts as a packet, and in `gaps` if it names a
// packet that the line has not delivered.
struct StreamCounters {
  std::uint64_t packets = 0;
  // Malformed, of another channel or an old epoch, or with the last number.
  std::uint64_t rejected = 0;
  std::uint64_t first = 0;  // arrived here before the other line had it
  std::uint64_t duplicates = 0;
  std::uint64_t gaps = 0;
};

struct FeedHandlerConfig {
  Product channel = Product::kFuture;
  std::size_t option_count = 0;  // for the channel of the options
  // The feed counts as silent after this time without a packet on either line.
  TimeNs silence_limit = 5 * kMillisecond;
  std::size_t max_resting_orders = kMaxRestingOrders;
};

// Rebuilds the order book of one channel from its two lines and its snapshots,
// although the network may lose, delay, repeat and reorder packets.
//
// It never asks for a packet again. The other line usually has it, and if not,
// the next snapshot covers it.
class FeedHandler {
 public:
  static constexpr std::size_t kMaxBufferedPackets = 256;

  FeedHandler(const FeedHandlerConfig& config, TimeNs now);

  FeedUpdate OnPacket(TimeNs now, FeedStream stream,
                      std::span<const std::byte> packet);
  void OnTimer(TimeNs now);
  [[nodiscard]] TimeNs NextTimer() const;

  [[nodiscard]] FeedState state() const { return state_; }
  [[nodiscard]] bool silent() const { return silent_; }
  // Whether the book is up to date and at the end of a transaction.
  [[nodiscard]] bool book_ready() const {
    return state_ == FeedState::kInSync && !in_transaction_;
  }
  [[nodiscard]] const OrderBook& book() const { return book_; }
  [[nodiscard]] std::uint16_t epoch() const { return epoch_; }
  // The packet that the book needs next.
  [[nodiscard]] std::uint64_t next_seq() const { return next_seq_; }

  [[nodiscard]] const StreamCounters& counters(FeedStream stream) const {
    return counters_[static_cast<std::size_t>(stream)];
  }
  [[nodiscard]] std::uint64_t failed_audits() const { return failed_audits_; }
  // Messages that made no sense for the book.
  [[nodiscard]] std::uint64_t book_errors() const { return book_errors_; }
  // How often the buffer or the book was full, so that only a snapshot helped.
  [[nodiscard]] std::uint64_t overflows() const { return overflows_; }

 private:
  struct BufferedPacket {
    std::uint64_t seq = 0;  // 0: empty
    std::size_t size = 0;
    std::array<std::byte, kMaxPacketBytes> bytes{};
  };

  [[nodiscard]] bool Accepts(FeedStream stream,
                             std::span<const std::byte> packet) const;
  void CountLine(FeedStream line, const PacketHeader& header);
  FeedUpdate OnIncremental(FeedStream line, const PacketHeader& header,
                           std::span<const std::byte> packet);
  FeedUpdate OnSnapshot(const PacketHeader& header,
                        std::span<const std::byte> packet);
  // The whole cycle has arrived.
  FeedUpdate OnSnapshotComplete(std::uint64_t digest);

  void Buffer(std::uint64_t seq, std::span<const std::byte> packet);
  void ClearBuffer();
  // Applies the packet `next_seq_`.
  void Apply(std::span<const std::byte> packet);
  // Applies the buffered packets that come next, and updates the state.
  FeedUpdate CatchUp();
  void ForgetBook();

  FeedHandlerConfig config_;
  FeedState state_ = FeedState::kWaiting;
  bool silent_ = false;
  TimeNs last_packet_;
  std::uint16_t epoch_ = 0;

  OrderBook book_;
  std::uint64_t next_seq_ = 1;
  // In any packet or heartbeat of this epoch. While it is not below next_seq_,
  // something is missing.
  std::uint64_t highest_seq_ = 0;
  bool in_transaction_ = false;
  std::vector<BufferedPacket> buffer_;  // packet n is in slot n % size

  // The snapshot cycle that is arriving.
  OrderBook snapshot_book_;
  SnapshotBegin snapshot_ = {};
  bool snapshot_open_ = false;
  std::uint64_t next_snapshot_packet_ = 1;

  std::array<StreamCounters, kFeedStreamCount> counters_{};
  std::array<std::uint64_t, 2> last_seq_of_line_{};
  std::uint64_t failed_audits_ = 0;
  std::uint64_t book_errors_ = 0;
  std::uint64_t overflows_ = 0;
};

}  // namespace strikeline

#endif  // STRIKELINE_FEED_FEED_HANDLER_H_
