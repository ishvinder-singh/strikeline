#include "tests/exchange/feed_checker.h"

#include <algorithm>
#include <cstddef>
#include <span>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include "base/types.h"
#include "book/order_book.h"
#include "gtest/gtest.h"
#include "protocol/feed_decoder.h"
#include "protocol/feed_messages.h"
#include "protocol/wire.h"
#include "tests/exchange/message_dump.h"
#include "tests/protocol/describe.h"

namespace strikeline {
namespace {

OrderBook MakeBook(Product channel, std::size_t option_count) {
  return channel == Product::kFuture ? OrderBook(kFutureId, 1)
                                     : OrderBook(1, option_count);
}

// Every message must make sense, also in the fields that repeat what the book
// knows about the order.
template <class Message>
void Apply(OrderBook& book, const Message& m) {
  if constexpr (std::is_same_v<Message, OrderAdd>) {
    EXPECT_EQ(book.Add({.id = m.order_id,
                        .instrument = m.instrument,
                        .side = m.side,
                        .price = m.price,
                        .qty = m.qty}),
              BookError::kNone);
  } else if constexpr (requires { m.order_id; }) {
    const OrderBook::Slot slot = book.Find(m.order_id);
    ASSERT_NE(slot, OrderBook::kNoSlot);
    EXPECT_EQ(book.order(slot).instrument, m.instrument);
    EXPECT_EQ(book.order(slot).side, m.side);
    if constexpr (std::is_same_v<Message, OrderDelete>) {
      EXPECT_EQ(book.Delete(m.order_id), BookError::kNone);
    } else if constexpr (std::is_same_v<Message, OrderReduce>) {
      EXPECT_LT(m.new_qty, book.order(slot).qty);
      EXPECT_EQ(book.Reduce(m.order_id, m.new_qty), BookError::kNone);
    } else {
      EXPECT_EQ(slot, book.Front(m.instrument, m.side));
      EXPECT_EQ(book.order(slot).price, m.price);
      EXPECT_EQ(book.Execute(m.order_id, m.qty), BookError::kNone);
    }
  }
}

}  // namespace

FeedChecker::FeedChecker(Product channel, std::size_t option_count)
    : channel_(channel),
      book_(MakeBook(channel, option_count)),
      snapshot_book_(MakeBook(channel, option_count)) {}

void FeedChecker::OnPacket(FeedStream stream,
                           std::span<const std::byte> packet) {
  ASSERT_EQ(CheckPacket(packet), PacketError::kNone);
  ASSERT_LE(packet.size(), kMaxPacketBytes);
  const auto header = Load<PacketHeader>(packet);
  EXPECT_EQ(header.channel, channel_);

  if (stream == FeedStream::kLineB) {
    ASSERT_GE(line_a_.size(), packet.size());
    EXPECT_TRUE(
        std::ranges::equal(std::span(line_a_).first(packet.size()), packet));
    line_a_.erase(line_a_.begin(), line_a_.begin() + std::ssize(packet));
    return;
  }

  DumpPacket(packet);
  EXPECT_EQ(header.epoch, epoch_);
  if (stream == FeedStream::kSnapshot) {
    OnSnapshot(header, packet);
    return;
  }
  line_a_.insert(line_a_.end(), packet.begin(), packet.end());
  headers_.push_back(header);
  if (header.kind == PacketKind::kHeartbeat) {
    EXPECT_EQ(header.seq, seq_);
    EXPECT_EQ(header.msg_count, 0);
    EXPECT_FALSE(transaction_open_);
  } else {
    OnIncremental(header, packet);
  }
}

void FeedChecker::OnIncremental(const PacketHeader& header,
                                std::span<const std::byte> packet) {
  EXPECT_EQ(header.kind, PacketKind::kIncremental);
  EXPECT_EQ(header.seq, ++seq_);
  EXPECT_GT(header.msg_count, 0);
  if (!std::exchange(transaction_open_, true)) transactions_.emplace_back();
  ForEachMessage(packet, [this]<class Message>(const Message& message) {
    Apply(book_, message);
    if constexpr (std::is_same_v<Message, OrderExecute>)
      executed_qty_ += message.qty;
  });
  const std::vector<std::string> lines = DescribePacket(packet);
  transactions_.back().insert(transactions_.back().end(), lines.begin(),
                              lines.end());
  if ((header.flags & kLastPacket) != 0) transaction_open_ = false;
}

void FeedChecker::OnSnapshot(const PacketHeader& header,
                             std::span<const std::byte> packet) {
  EXPECT_EQ(header.kind, PacketKind::kSnapshot);
  EXPECT_EQ(header.seq, ++snapshot_seq_);
  EXPECT_FALSE(transaction_open_);
  ForEachMessage(packet, [this]<class Message>(const Message& m) {
    if constexpr (std::is_same_v<Message, SnapshotBegin>) {
      EXPECT_FALSE(std::exchange(cycle_open_, true));
      EXPECT_EQ(m.last_seq, seq_);
      EXPECT_EQ(m.cycle, ++cycle_);
      EXPECT_EQ(m.order_count, book_.order_count());
      snapshot_book_.Clear();
    } else if constexpr (std::is_same_v<Message, SnapshotEnd>) {
      EXPECT_TRUE(std::exchange(cycle_open_, false));
      EXPECT_EQ(m.cycle, cycle_);
      EXPECT_EQ(m.order_count, snapshot_book_.order_count());
      // The digest covers the priority of the orders too.
      EXPECT_EQ(m.book_digest, snapshot_book_.Digest());
      EXPECT_EQ(m.book_digest, book_.Digest());
      ++snapshots_;
    } else {
      Apply(snapshot_book_, m);
    }
  });
  EXPECT_EQ((header.flags & kLastPacket) != 0, !cycle_open_);
}

void FeedChecker::OnRestart() {
  ++epoch_;
  seq_ = snapshot_seq_ = cycle_ = 0;
  book_.Clear();
}

void FeedChecker::ExpectAtRest() const {
  EXPECT_TRUE(line_a_.empty());
  EXPECT_FALSE(transaction_open_);
  EXPECT_FALSE(cycle_open_);
}

std::vector<std::vector<std::string>> FeedChecker::TakeTransactions() {
  return std::exchange(transactions_, {});
}

std::vector<PacketHeader> FeedChecker::TakeHeaders() {
  return std::exchange(headers_, {});
}

}  // namespace strikeline
