#include "feed/feed_handler.h"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>

#include "base/time.h"
#include "base/types.h"
#include "book/order_book.h"
#include "exchange/exchange_config.h"
#include "gtest/gtest.h"
#include "protocol/feed_messages.h"
#include "protocol/order_messages.h"
#include "tests/exchange/test_market.h"
#include "tests/feed/feed_tape.h"
#include "tests/protocol/packet_builder.h"

namespace strikeline {
namespace {

constexpr FeedStream kA = FeedStream::kLineA;
constexpr FeedStream kB = FeedStream::kLineB;
constexpr FeedStream kSnap = FeedStream::kSnapshot;
constexpr TimeNs kSilence = 5 * kMillisecond;
constexpr FeedHandlerConfig kFutureConfig = {.channel = Product::kFuture,
                                             .silence_limit = kSilence};

// A packet of epoch 1 that ends its transaction.
template <class... Messages>
Bytes Packet(Product channel, PacketKind kind, std::uint64_t seq,
             const Messages&... messages) {
  return MakePacket({.seq = seq,
                     .epoch = 1,
                     .channel = channel,
                     .kind = kind,
                     .flags = kLastPacket},
                    messages...);
}

// Receives the future's channel, where each move is one packet.
class FutureFeed {
 public:
  FutureFeed() {
    for (int i = 0; i < 300; ++i) {
      moves_.push_back(tape_.MoveFuture(500'025 + 50 * i).at(0));
      heartbeats_.push_back(tape_.Heartbeat().at(0));
      snapshots_.push_back(tape_.Snapshot().at(0));
    }
  }

  // These deliver the packet with this number, or the heartbeat or snapshot
  // that the exchange sent after it.
  FeedUpdate Deliver(FeedStream line, std::size_t seq) {
    return handler_.OnPacket(0, line, moves_.at(seq - 1));
  }
  FeedUpdate DeliverHeartbeatAfter(FeedStream line, std::size_t seq) {
    return handler_.OnPacket(0, line, heartbeats_.at(seq - 1));
  }
  FeedUpdate DeliverSnapshotAfter(std::size_t seq) {
    return handler_.OnPacket(0, kSnap, snapshots_.at(seq - 1));
  }

  // Whether the book is the exchange's after this packet, and nothing is known
  // to be missing.
  void ExpectInSyncAfter(std::uint64_t seq) const {
    EXPECT_EQ(handler_.state(), FeedState::kInSync);
    EXPECT_EQ(handler_.next_seq(), seq + 1);
    EXPECT_EQ(handler_.book().Digest(), tape_.digests().at({1, seq}));
  }
  void ExpectGapAt(std::uint64_t seq) const {
    EXPECT_EQ(handler_.state(), FeedState::kGap);
    EXPECT_EQ(handler_.next_seq(), seq);
  }

  FeedHandler& handler() { return handler_; }

 private:
  FeedTape tape_{SmallExchange(), Product::kFuture};
  std::vector<Bytes> moves_;
  std::vector<Bytes> heartbeats_;
  std::vector<Bytes> snapshots_;
  FeedHandler handler_{kFutureConfig, 0};
};

TEST(FeedHandler, ArbitratesTwoLines) {
  FutureFeed feed;
  EXPECT_EQ(feed.handler().state(), FeedState::kWaiting);
  EXPECT_TRUE(feed.Deliver(kA, 1).book_ready);
  feed.ExpectInSyncAfter(1);
  EXPECT_FALSE(feed.Deliver(kB, 1).book_ready);  // has it already

  // Line A loses packet 2, and line B delivers it after packet 4.
  EXPECT_FALSE(feed.Deliver(kA, 3).book_ready);
  feed.ExpectGapAt(2);
  EXPECT_FALSE(feed.Deliver(kA, 4).book_ready);
  EXPECT_TRUE(feed.Deliver(kB, 2).book_ready);
  feed.ExpectInSyncAfter(4);

  // Two holes: closing the first is not enough.
  feed.Deliver(kA, 6);
  feed.Deliver(kA, 8);
  EXPECT_FALSE(feed.Deliver(kB, 5).book_ready);
  feed.ExpectGapAt(7);
  EXPECT_TRUE(feed.Deliver(kB, 7).book_ready);
  feed.ExpectInSyncAfter(8);

  // Nothing follows packet 9, so only a heartbeat can reveal its loss.
  feed.DeliverHeartbeatAfter(kA, 8);
  feed.ExpectInSyncAfter(8);
  feed.DeliverHeartbeatAfter(kA, 9);
  feed.ExpectGapAt(9);
  EXPECT_TRUE(feed.Deliver(kB, 9).book_ready);
  feed.ExpectInSyncAfter(9);
}

TEST(FeedHandler, RecoversFromSnapshot) {
  FutureFeed feed;
  feed.Deliver(kA, 1);
  feed.Deliver(kA, 2);
  // Packet 3 is lost on both lines.
  feed.Deliver(kA, 4);
  feed.Deliver(kA, 6);
  feed.Deliver(kB, 6);

  // A snapshot from before the gap changes nothing.
  EXPECT_FALSE(feed.DeliverSnapshotAfter(1).snapshot_installed);
  feed.ExpectGapAt(3);

  // One that covers packet 3 closes the first hole, and buffered packet 4 needs
  // no second application.
  const FeedUpdate update = feed.DeliverSnapshotAfter(5);
  EXPECT_TRUE(update.snapshot_installed);
  EXPECT_TRUE(update.book_ready);
  feed.ExpectInSyncAfter(6);

  // Late copies are duplicates.
  feed.Deliver(kB, 3);
  feed.Deliver(kB, 5);
  feed.ExpectInSyncAfter(6);
}

TEST(FeedHandler, SnapshotStartsALateReceiver) {
  FutureFeed feed;
  EXPECT_TRUE(feed.DeliverSnapshotAfter(7).snapshot_installed);
  feed.ExpectInSyncAfter(7);

  FutureFeed other;
  other.Deliver(kA, 7);
  other.ExpectGapAt(1);
  EXPECT_TRUE(other.DeliverSnapshotAfter(6).book_ready);
  other.ExpectInSyncAfter(7);
}

TEST(FeedHandler, SnapshotMayOvertakeThePacketsItCovers) {
  FutureFeed feed;
  feed.Deliver(kA, 1);
  const FeedUpdate update = feed.DeliverSnapshotAfter(3);
  EXPECT_TRUE(update.snapshot_installed);
  feed.ExpectInSyncAfter(3);
  feed.Deliver(kA, 2);
  feed.Deliver(kA, 3);
  feed.ExpectInSyncAfter(3);
  EXPECT_TRUE(feed.Deliver(kA, 4).book_ready);
  feed.ExpectInSyncAfter(4);
}

TEST(FeedHandler, SnapshotWithLaterHoleStaysInGap) {
  FutureFeed feed;
  feed.Deliver(kA, 1);
  feed.Deliver(kA, 3);  // 2 is missing
  feed.Deliver(kA, 5);  // 4 as well
  const FeedUpdate update = feed.DeliverSnapshotAfter(2);
  EXPECT_TRUE(update.snapshot_installed);
  EXPECT_FALSE(update.book_ready);
  feed.ExpectGapAt(4);

  // The same if only a heartbeat knows of the later packet.
  FutureFeed other;
  other.Deliver(kA, 1);
  other.DeliverHeartbeatAfter(kA, 5);
  EXPECT_FALSE(other.DeliverSnapshotAfter(3).book_ready);
  other.ExpectGapAt(4);
}

TEST(FeedHandler, OverflowNeedsSnapshot) {
  constexpr std::size_t kMissing = 2;
  constexpr std::size_t kLast = kMissing + FeedHandler::kMaxBufferedPackets;
  FutureFeed full;
  full.Deliver(kA, 1);
  for (std::size_t seq = kMissing + 1; seq <= kLast; ++seq)
    full.Deliver(kA, seq);
  EXPECT_EQ(full.handler().overflows(), 0u);
  EXPECT_TRUE(full.Deliver(kB, kMissing).book_ready);
  full.ExpectInSyncAfter(kLast);

  FutureFeed feed;
  feed.Deliver(kA, 1);
  for (std::size_t seq = kMissing + 1; seq <= kLast + 1; ++seq)
    feed.Deliver(kA, seq);
  EXPECT_EQ(feed.handler().overflows(), 1u);
  // Now the missing packet does not help.
  EXPECT_FALSE(feed.Deliver(kB, kMissing).book_ready);
  feed.ExpectGapAt(kMissing + 1);
  feed.Deliver(kA, kLast + 2);
  EXPECT_TRUE(feed.DeliverSnapshotAfter(kLast).book_ready);
  feed.ExpectInSyncAfter(kLast + 2);
}

// After an overflow, the slower line may still bring packets from before it.
TEST(FeedHandler, LatePacketsDoNotReplaceNewerOnes) {
  constexpr std::size_t kLast = 3 + FeedHandler::kMaxBufferedPackets;
  FutureFeed feed;
  feed.Deliver(kA, 1);
  for (std::size_t seq = 3; seq <= kLast; ++seq) feed.Deliver(kA, seq);
  feed.Deliver(kB, 3);
  EXPECT_EQ(feed.handler().overflows(), 1u);
  EXPECT_TRUE(feed.DeliverSnapshotAfter(kLast - 1).book_ready);
  feed.ExpectInSyncAfter(kLast);
}

TEST(FeedHandler, FullBookNeedsSnapshot) {
  FeedHandler handler({.channel = Product::kOptions, .option_count = 1}, 0);
  std::uint64_t seq = 0;
  const auto deliver = [&](OrderId id, std::int32_t price) {
    return handler.OnPacket(
        0, kA,
        Packet(Product::kOptions, PacketKind::kIncremental, ++seq,
               OrderAdd{.instrument = 1,
                        .order_id = id,
                        .price = Price(price),
                        .qty = 1}));
  };
  for (std::size_t i = 1; i <= kMaxLevels; ++i)
    EXPECT_TRUE(deliver(i, 10 * static_cast<std::int32_t>(i)).book_ready);
  EXPECT_FALSE(deliver(1'000, 10'000).book_ready);
  EXPECT_EQ(handler.overflows(), 1u);
  EXPECT_EQ(handler.book_errors(), 1u);
  EXPECT_EQ(handler.state(), FeedState::kGap);
  EXPECT_EQ(handler.book().order_count(), 0u);
  EXPECT_FALSE(deliver(1'001, 10).book_ready);

  const Bytes empty_snapshot =
      Packet(Product::kOptions, PacketKind::kSnapshot, 1,
             SnapshotBegin{.last_seq = seq, .cycle = 1},
             SnapshotEnd{.cycle = 1, .book_digest = OrderBook(1, 1).Digest()});
  EXPECT_TRUE(handler.OnPacket(0, kSnap, empty_snapshot).book_ready);
}

// The exchange never gets that far, but a damaged packet can say so.
TEST(FeedHandler, RefusesTheLastSequenceNumber) {
  constexpr std::uint64_t kLast = std::numeric_limits<std::uint64_t>::max();
  FeedHandler handler(kFutureConfig, 0);
  const std::uint64_t digest = handler.book().Digest();
  handler.OnPacket(0, kSnap,
                   Packet(Product::kFuture, PacketKind::kSnapshot, 1,
                          SnapshotBegin{.last_seq = kLast - 1, .cycle = 1},
                          SnapshotEnd{.cycle = 1, .book_digest = digest}));
  EXPECT_EQ(handler.next_seq(), kLast);
  handler.OnPacket(0, kA,
                   Packet(Product::kFuture, PacketKind::kIncremental, kLast));
  EXPECT_EQ(handler.next_seq(), kLast);
  EXPECT_EQ(handler.counters(kA).rejected, 1u);
}

TEST(FeedHandler, NewEpochRestarts) {
  FeedTape tape(SmallExchange(), Product::kFuture);
  FeedHandler handler(kFutureConfig, 0);
  const auto deliver = [&](FeedStream stream, const std::vector<Bytes>& all) {
    return handler.OnPacket(0, stream, all.at(0));
  };
  const std::vector<Bytes> old_first = tape.MoveFuture(500'025);
  const std::vector<Bytes> old_second = tape.MoveFuture(500'075);
  const std::vector<Bytes> old_third = tape.MoveFuture(500'125);
  const std::vector<Bytes> old_snapshot = tape.Snapshot();
  deliver(kA, old_first);
  deliver(kA, old_third);  // buffered

  tape.Restart();
  deliver(kB, tape.Heartbeat());  // before the first packet of the epoch
  EXPECT_EQ(handler.epoch(), 2);
  EXPECT_EQ(handler.state(), FeedState::kWaiting);
  EXPECT_EQ(handler.book().order_count(), 0u);

  // What the old epoch still has on the way is dropped.
  deliver(kA, old_second);
  deliver(kSnap, old_snapshot);
  EXPECT_EQ(handler.state(), FeedState::kWaiting);
  EXPECT_EQ(handler.counters(kA).rejected, 1u);
  EXPECT_EQ(handler.counters(kSnap).rejected, 1u);

  EXPECT_TRUE(deliver(kA, tape.MoveFuture(499'975)).book_ready);
  EXPECT_EQ(handler.next_seq(), 2u);
  EXPECT_EQ(handler.book().Digest(), tape.digest());

  // A snapshot can be the first sign of an epoch, and starts the book at once.
  tape.Restart();
  tape.MoveFuture(500'025);
  EXPECT_TRUE(deliver(kSnap, tape.Snapshot()).book_ready);
  EXPECT_EQ(handler.epoch(), 3);
  EXPECT_EQ(handler.book().Digest(), tape.digest());
}

TEST(FeedHandler, ReportsSilence) {
  FeedTape tape(SmallExchange(), Product::kFuture);
  const Bytes first = tape.MoveFuture(500'025).at(0);
  const Bytes heartbeat = tape.Heartbeat().at(0);
  const Bytes snapshot = tape.Snapshot().at(0);
  FeedHandler handler(kFutureConfig, 100);
  EXPECT_EQ(handler.NextTimer(), 100 + kSilence);

  handler.OnPacket(1'000, kA, first);
  handler.OnPacket(2'000, kB, heartbeat);
  handler.OnPacket(3'000, kSnap, snapshot);  // on neither line
  handler.OnPacket(4'000, kA, {});           // not a packet
  EXPECT_EQ(handler.NextTimer(), 2'000 + kSilence);
  handler.OnTimer(1'999 + kSilence);
  EXPECT_FALSE(handler.silent());
  handler.OnTimer(2'000 + kSilence);
  EXPECT_TRUE(handler.silent());
  EXPECT_EQ(handler.NextTimer(), kNever);
  EXPECT_EQ(handler.state(), FeedState::kInSync);

  handler.OnPacket(kSecond, kB, heartbeat);
  EXPECT_FALSE(handler.silent());
  EXPECT_EQ(handler.NextTimer(), kSecond + kSilence);
}

TEST(FeedHandler, AuditRepairsDivergence) {
  FutureFeed feed;
  feed.Deliver(kA, 1);
  const FeedUpdate good = feed.DeliverSnapshotAfter(1);
  EXPECT_TRUE(good.audited_digest.has_value());
  EXPECT_FALSE(good.snapshot_installed);

  // A checksum would find this damage; without one, only an audit can.
  feed.handler().OnPacket(
      0, kA,
      Packet(Product::kFuture, PacketKind::kIncremental, 2,
             OrderAdd{.order_id = 77, .price = Price(500'000), .qty = 5}));
  EXPECT_EQ(feed.handler().state(), FeedState::kInSync);

  const std::uint64_t wrong = feed.handler().book().Digest();
  const FeedUpdate bad = feed.DeliverSnapshotAfter(2);
  EXPECT_EQ(bad.audited_digest, wrong);
  EXPECT_TRUE(bad.snapshot_installed);
  EXPECT_TRUE(bad.book_ready);
  EXPECT_EQ(feed.handler().failed_audits(), 1u);
  feed.ExpectInSyncAfter(2);
}

TEST(FeedHandler, CountsPerLine) {
  FutureFeed feed;
  feed.Deliver(kA, 1);
  feed.Deliver(kB, 1);
  feed.Deliver(kB, 2);
  feed.Deliver(kB, 3);
  feed.Deliver(kA, 3);  // line A has lost packet 2
  feed.Deliver(kA, 3);
  feed.DeliverHeartbeatAfter(kA, 3);
  feed.DeliverHeartbeatAfter(kA, 4);  // and packet 4
  feed.Deliver(kB, 6);                // buffered
  feed.Deliver(kA, 6);
  feed.handler().OnPacket(0, kB, {});
  feed.handler().OnPacket(0, kB,
                          Packet(Product::kFuture, PacketKind::kSnapshot, 1));
  feed.handler().OnPacket(0, kA,
                          Packet(Product::kOptions, PacketKind::kHeartbeat, 1));

  const StreamCounters& a = feed.handler().counters(kA);
  EXPECT_EQ(a.packets, 7u);
  EXPECT_EQ(a.first, 1u);
  EXPECT_EQ(a.duplicates, 3u);
  EXPECT_EQ(a.gaps, 3u);  // before 3, 4 and 6
  EXPECT_EQ(a.rejected, 1u);
  const StreamCounters& b = feed.handler().counters(kB);
  EXPECT_EQ(b.packets, 6u);
  EXPECT_EQ(b.first, 3u);
  EXPECT_EQ(b.duplicates, 1u);
  EXPECT_EQ(b.gaps, 1u);
  EXPECT_EQ(b.rejected, 2u);
}

// 60 options with a quote on each side, so that changes and snapshots need
// several packets.
class OptionsFeed {
 public:
  OptionsFeed() : tape_(Config(), Product::kOptions) {}

  static ExchangeConfig Config() {
    ExchangeConfig config = SmallExchange();
    config.option_count = 60;
    return config;
  }
  std::vector<Bytes> Refresh(std::int32_t bid) {
    std::vector<QuoteEntry> entries;
    for (InstrumentId option = 1; option <= 60; ++option)
      entries.push_back(Quote(option, bid, 5, bid + 20, 5));
    return tape_.EnterQuotes(entries);
  }

  FeedTape& tape() { return tape_; }
  FeedHandler& handler() { return handler_; }

 private:
  FeedTape tape_;
  FeedHandler handler_{{.channel = Product::kOptions, .option_count = 60}, 0};
};

TEST(Feed, SignalsOnlyAtTransactionEnd) {
  OptionsFeed feed;
  for (const std::int32_t bid : {100, 110}) {
    const std::vector<Bytes> packets = feed.Refresh(bid);
    ASSERT_GE(packets.size(), 3u);
    for (std::size_t i = 0; i < packets.size(); ++i) {
      EXPECT_EQ(feed.handler().OnPacket(0, kA, packets[i]).book_ready,
                i + 1 == packets.size());
    }
    EXPECT_EQ(feed.handler().book().Digest(), feed.tape().digest());
  }

  // Closing a gap in the middle of a transaction gives no signal either.
  const std::vector<Bytes> packets = feed.Refresh(120);
  feed.handler().OnPacket(0, kA, packets.at(1));
  EXPECT_FALSE(feed.handler().OnPacket(0, kB, packets.at(0)).book_ready);
  EXPECT_EQ(feed.handler().state(), FeedState::kInSync);
}

TEST(FeedHandler, DropsIncompleteSnapshot) {
  OptionsFeed feed;
  feed.Refresh(100);
  const auto deliver = [&](const std::vector<Bytes>& packets,
                           const std::vector<std::size_t>& order) {
    for (const std::size_t i : order)
      feed.handler().OnPacket(0, kSnap, packets.at(i));
    return feed.handler().state() == FeedState::kInSync;
  };
  ASSERT_EQ(feed.tape().Snapshot().size(), 3u);
  EXPECT_FALSE(deliver(feed.tape().Snapshot(), {1, 2}));
  EXPECT_FALSE(deliver(feed.tape().Snapshot(), {0, 2}));
  EXPECT_FALSE(deliver(feed.tape().Snapshot(), {0, 1}));
  EXPECT_FALSE(deliver(feed.tape().Snapshot(), {0, 2, 1}));

  // One wrong quantity: the order count is right, but not the digest.
  std::vector<Bytes> damaged = feed.tape().Snapshot();
  damaged[1].back() ^= std::byte{1};
  EXPECT_FALSE(deliver(damaged, {0, 1, 2}));

  // A repeated packet does no harm.
  EXPECT_TRUE(deliver(feed.tape().Snapshot(), {0, 0, 1, 1, 2}));
  EXPECT_EQ(feed.handler().book().Digest(), feed.tape().digest());
}

}  // namespace
}  // namespace strikeline
