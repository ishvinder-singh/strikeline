#ifndef STRIKELINE_MAKER_FEED_JOURNAL_H_
#define STRIKELINE_MAKER_FEED_JOURNAL_H_

#include <cstddef>
#include <cstdint>
#include <span>

#include "base/time.h"
#include "base/types.h"
#include "feed/feed_handler.h"
#include "journal/records.h"
#include "protocol/feed_messages.h"
#include "protocol/wire.h"

namespace strikeline {

// The market maker hands packets to its feed handlers through this class, which
// also records what happens to the book. `Sink` has a function Journal(Record).
template <class Sink>
class FeedJournal {
 public:
  FeedJournal(Actor actor, Product channel, Sink& sink)
      : actor_(actor), channel_(channel), sink_(sink) {}

  FeedUpdate OnPacket(TimeNs now, FeedStream stream,
                      std::span<const std::byte> packet, FeedHandler& feed) {
    // The handler counts and ignores it.
    if (packet.size() < sizeof(PacketHeader))
      return feed.OnPacket(now, stream, packet);
    const auto header = Load<PacketHeader>(packet);
    Write(now, PacketReceived{.seq = header.seq,
                              .channel = channel_,
                              .stream = static_cast<std::uint8_t>(stream),
                              .kind = static_cast<std::uint8_t>(header.kind)});
    const FeedState before = feed.state();
    const FeedUpdate update = feed.OnPacket(now, stream, packet);
    if (update.audited_digest) {
      Write(now, Audit{.last_seq = feed.next_seq() - 1,
                       .digest = *update.audited_digest,
                       .epoch = feed.epoch(),
                       .channel = channel_});
    }
    if (update.snapshot_installed) WriteEvent<SnapshotInstalled>(now, feed);
    if (before == FeedState::kInSync && feed.state() == FeedState::kGap)
      WriteEvent<GapOpened>(now, feed);
    if (before == FeedState::kGap && feed.state() == FeedState::kInSync)
      WriteEvent<GapClosed>(now, feed);
    return update;
  }

  void OnTimer(TimeNs now, FeedHandler& feed) {
    if (feed.NextTimer() > now) return;
    feed.OnTimer(now);
    if (feed.silent()) WriteEvent<SilenceStarted>(now, feed);
  }

 private:
  template <class Body>
  void Write(TimeNs now, const Body& body) {
    sink_.Journal(MakeRecord(now, actor_, body));
  }
  template <class Event>
  void WriteEvent(TimeNs now, const FeedHandler& feed) {
    Write(now, Event{.next_seq = feed.next_seq(),
                     .epoch = feed.epoch(),
                     .channel = channel_});
  }

  Actor actor_;
  Product channel_;
  Sink& sink_;
};

}  // namespace strikeline

#endif  // STRIKELINE_MAKER_FEED_JOURNAL_H_
