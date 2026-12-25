#include "feed/feed_handler.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <span>
#include <type_traits>
#include <utility>

#include "base/time.h"
#include "base/types.h"
#include "book/order_book.h"
#include "protocol/feed_decoder.h"
#include "protocol/feed_messages.h"
#include "protocol/wire.h"

namespace strikeline {
namespace {

Order ToOrder(const OrderAdd& message) {
  return {.id = message.order_id,
          .instrument = message.instrument,
          .side = message.side,
          .price = message.price,
          .qty = message.qty};
}

template <class Message>
BookError Change(OrderBook& book, const Message& message) {
  if constexpr (std::is_same_v<Message, OrderAdd>) {
    return book.Add(ToOrder(message));
  } else if constexpr (std::is_same_v<Message, OrderDelete>) {
    return book.Delete(message.order_id);
  } else if constexpr (std::is_same_v<Message, OrderReduce>) {
    return book.Reduce(message.order_id, message.new_qty);
  } else if constexpr (std::is_same_v<Message, OrderExecute>) {
    return book.Execute(message.order_id, message.qty);
  } else {
    return BookError::kNone;  // not in an incremental packet
  }
}

OrderBook MakeBook(const FeedHandlerConfig& config) {
  return config.channel == Product::kFuture
             ? OrderBook(kFutureId, 1, config.max_resting_orders)
             : OrderBook(1, config.option_count, config.max_resting_orders);
}

}  // namespace

FeedHandler::FeedHandler(const FeedHandlerConfig& config, TimeNs now)
    : config_(config),
      last_packet_(now),
      book_(MakeBook(config)),
      buffer_(kMaxBufferedPackets),
      snapshot_book_(MakeBook(config)) {}

FeedUpdate FeedHandler::OnPacket(TimeNs now, FeedStream stream,
                                 std::span<const std::byte> packet) {
  StreamCounters& counters = counters_[static_cast<std::size_t>(stream)];
  ++counters.packets;
  if (!Accepts(stream, packet)) {
    ++counters.rejected;
    return {};
  }
  const auto header = Load<PacketHeader>(packet);
  if (header.epoch > epoch_) {
    epoch_ = header.epoch;
    highest_seq_ = 0;
    last_seq_of_line_ = {};
    next_snapshot_packet_ = 1;
    ForgetBook();
  }
  if (stream == FeedStream::kSnapshot) return OnSnapshot(header, packet);

  last_packet_ = now;
  silent_ = false;
  CountLine(stream, header);
  highest_seq_ = std::max(highest_seq_, header.seq);
  if (header.kind == PacketKind::kIncremental)
    return OnIncremental(stream, header, packet);
  if (header.seq >= next_seq_) state_ = FeedState::kGap;
  return {};
}

bool FeedHandler::Accepts(FeedStream stream,
                          std::span<const std::byte> packet) const {
  if (CheckPacket(packet) != PacketError::kNone) return false;
  const auto header = Load<PacketHeader>(packet);
  // After this number, next_seq_ would be 0, which marks an empty slot.
  if (header.seq == std::numeric_limits<std::uint64_t>::max()) return false;
  return header.channel == config_.channel && header.epoch >= epoch_ &&
         (header.kind == PacketKind::kSnapshot) ==
             (stream == FeedStream::kSnapshot);
}

void FeedHandler::CountLine(FeedStream line, const PacketHeader& header) {
  std::uint64_t& last = last_seq_of_line_[static_cast<std::size_t>(line)];
  if (header.seq <= last) return;
  const bool is_next =
      header.kind == PacketKind::kIncremental && header.seq == last + 1;
  if (!is_next) ++counters_[static_cast<std::size_t>(line)].gaps;
  last = header.seq;
}

// Incremental packets

FeedUpdate FeedHandler::OnIncremental(FeedStream line,
                                      const PacketHeader& header,
                                      std::span<const std::byte> packet) {
  StreamCounters& counters = counters_[static_cast<std::size_t>(line)];
  if (header.seq < next_seq_ ||
      buffer_[header.seq % kMaxBufferedPackets].seq == header.seq) {
    ++counters.duplicates;
    return {};
  }
  ++counters.first;
  if (header.seq > next_seq_) {
    Buffer(header.seq, packet);
    state_ = FeedState::kGap;
    return {};
  }
  Apply(packet);
  return CatchUp();
}

void FeedHandler::Buffer(std::uint64_t seq, std::span<const std::byte> packet) {
  BufferedPacket& slot = buffer_[seq % kMaxBufferedPackets];
  // The buffer has overflowed and begun again behind this packet, so it no
  // longer helps.
  if (slot.seq > seq) return;
  if (slot.seq >= next_seq_) {
    ++overflows_;
    ClearBuffer();
  }
  slot.seq = seq;
  slot.size = packet.size();
  std::memcpy(slot.bytes.data(), packet.data(), packet.size());
}

void FeedHandler::ClearBuffer() {
  for (BufferedPacket& packet : buffer_) packet.seq = 0;
}

void FeedHandler::Apply(std::span<const std::byte> packet) {
  bool full = false;
  ForEachMessage(packet, [&](const auto& message) {
    const BookError error = Change(book_, message);
    if (error != BookError::kNone) ++book_errors_;
    full |= error == BookError::kTooManyOrders ||
            error == BookError::kTooManyLevels;
  });
  ++next_seq_;
  in_transaction_ = (Load<PacketHeader>(packet).flags & kLastPacket) == 0;
  if (full) {
    ++overflows_;
    ForgetBook();
  }
}

FeedUpdate FeedHandler::CatchUp() {
  for (;;) {
    const BufferedPacket& next = buffer_[next_seq_ % kMaxBufferedPackets];
    if (next.seq != next_seq_) break;
    Apply(std::span(next.bytes).first(next.size));
  }
  state_ = next_seq_ > highest_seq_ ? FeedState::kInSync : FeedState::kGap;
  return {.book_ready = state_ == FeedState::kInSync && !in_transaction_};
}

void FeedHandler::ForgetBook() {
  state_ = FeedState::kWaiting;
  book_.Clear();
  next_seq_ = 1;
  in_transaction_ = false;
  ClearBuffer();
  snapshot_open_ = false;
}

// Snapshots

FeedUpdate FeedHandler::OnSnapshot(const PacketHeader& header,
                                   std::span<const std::byte> packet) {
  if (header.seq < next_snapshot_packet_) {
    ++counters_[static_cast<std::size_t>(FeedStream::kSnapshot)].duplicates;
    return {};
  }
  if (header.seq > next_snapshot_packet_) snapshot_open_ = false;
  next_snapshot_packet_ = header.seq + 1;

  FeedUpdate update;
  ForEachMessage(packet, [&](const auto& message) {
    using Message = std::remove_cvref_t<decltype(message)>;
    if constexpr (std::is_same_v<Message, SnapshotBegin>) {
      snapshot_open_ = true;
      snapshot_ = message;
      snapshot_book_.Clear();
    } else if constexpr (std::is_same_v<Message, OrderAdd>) {
      snapshot_open_ = snapshot_open_ &&
                       snapshot_book_.Add(ToOrder(message)) == BookError::kNone;
    } else if constexpr (std::is_same_v<Message, SnapshotEnd>) {
      const bool complete =
          snapshot_open_ && message.cycle == snapshot_.cycle &&
          message.order_count == snapshot_.order_count &&
          message.order_count == snapshot_book_.order_count() &&
          message.book_digest == snapshot_book_.Digest();
      snapshot_open_ = false;
      if (complete) update = OnSnapshotComplete(message.book_digest);
    }
  });
  return update;
}

FeedUpdate FeedHandler::OnSnapshotComplete(std::uint64_t digest) {
  const std::uint64_t next_seq = snapshot_.last_seq + 1;
  if (next_seq < next_seq_) return {};  // older than the book
  FeedUpdate update;
  if (state_ == FeedState::kInSync && next_seq == next_seq_) {
    update.audited_digest = book_.Digest();
    if (*update.audited_digest == digest) return update;
    ++failed_audits_;
  }
  std::swap(book_, snapshot_book_);
  next_seq_ = next_seq;
  in_transaction_ = false;
  update.book_ready = CatchUp().book_ready;
  update.snapshot_installed = true;
  return update;
}

// Silence

void FeedHandler::OnTimer(TimeNs now) {
  if (now >= last_packet_ + config_.silence_limit) silent_ = true;
}

TimeNs FeedHandler::NextTimer() const {
  return silent_ ? kNever : last_packet_ + config_.silence_limit;
}

}  // namespace strikeline
