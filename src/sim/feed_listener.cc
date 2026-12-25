#include "sim/feed_listener.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

#include "base/time.h"
#include "base/types.h"
#include "exchange/exchange_config.h"
#include "feed/feed_handler.h"
#include "journal/records.h"
#include "protocol/feed_messages.h"
#include "protocol/wire.h"
#include "sim/sim_client.h"
#include "sim/sim_config.h"
#include "world/world_config.h"

namespace strikeline {
namespace {

FeedHandlerConfig MakeHandlerConfig(const SimConfig& config, Product channel) {
  return {.channel = channel,
          .option_count = MakeExchangeConfig(config.world).option_count,
          .silence_limit = 5 * config.world.heartbeat_interval};
}

Actor ActorOf(Product channel) {
  return channel == Product::kFuture ? Actor::kHotPath : Actor::kFitPath;
}

template <class Event>
void JournalEvent(TimeNs now, Product channel, const FeedHandler& feed,
                  ClientSink& sink) {
  sink.Journal(MakeRecord(now, ActorOf(channel),
                          Event{.next_seq = feed.next_seq(),
                                .epoch = feed.epoch(),
                                .channel = channel}));
}

}  // namespace

FeedListener::FeedListener(const SimConfig& config)
    : configs_{MakeHandlerConfig(config, Product::kFuture),
               MakeHandlerConfig(config, Product::kOptions)},
      feeds_{FeedHandler(configs_[0], 0), FeedHandler(configs_[1], 0)} {}

void FeedListener::OnRestart(TimeNs now) {
  for (std::size_t i = 0; i < feeds_.size(); ++i)
    feeds_[i] = FeedHandler(configs_[i], now);
}

void FeedListener::OnFeedPacket(TimeNs now, Product channel, FeedStream stream,
                                std::span<const std::byte> packet,
                                ClientSink& sink) {
  FeedHandler& feed = feeds_[channel == Product::kFuture ? 0 : 1];
  const auto header = Load<PacketHeader>(packet);
  sink.Journal(MakeRecord(
      now, ActorOf(channel),
      PacketReceived{.seq = header.seq,
                     .channel = channel,
                     .stream = static_cast<std::uint8_t>(stream),
                     .kind = static_cast<std::uint8_t>(header.kind)}));
  const FeedState before = feed.state();
  const FeedUpdate update = feed.OnPacket(now, stream, packet);
  if (update.audited_digest) {
    sink.Journal(MakeRecord(now, ActorOf(channel),
                            Audit{.last_seq = feed.next_seq() - 1,
                                  .digest = *update.audited_digest,
                                  .epoch = feed.epoch(),
                                  .channel = channel}));
  }
  if (update.snapshot_installed)
    JournalEvent<SnapshotInstalled>(now, channel, feed, sink);
  if (before == FeedState::kInSync && feed.state() == FeedState::kGap)
    JournalEvent<GapOpened>(now, channel, feed, sink);
  if (before == FeedState::kGap && feed.state() == FeedState::kInSync)
    JournalEvent<GapClosed>(now, channel, feed, sink);
  if (update.book_ready) OnBookReady(now, channel, sink);
}

void FeedListener::OnTimer(TimeNs now, ClientSink& sink) {
  for (const Product channel : {Product::kFuture, Product::kOptions}) {
    FeedHandler& feed = feeds_[channel == Product::kFuture ? 0 : 1];
    if (feed.NextTimer() > now) continue;
    feed.OnTimer(now);
    if (feed.silent()) JournalEvent<SilenceStarted>(now, channel, feed, sink);
  }
}

TimeNs FeedListener::NextTimer() const {
  return std::min(feeds_[0].NextTimer(), feeds_[1].NextTimer());
}

std::optional<SimClient::Belief> FeedListener::BeliefAbout(
    Product channel) const {
  const FeedHandler& handler = feed(channel);
  if (handler.state() != FeedState::kInSync) return std::nullopt;
  return Belief{
      .last_packet = {.epoch = handler.epoch(), .seq = handler.next_seq() - 1},
      .book = &handler.book()};
}

}  // namespace strikeline
