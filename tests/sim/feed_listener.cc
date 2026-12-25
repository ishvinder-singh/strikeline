#include "tests/sim/feed_listener.h"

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
#include "maker/feed_journal.h"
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
  const FeedUpdate update = FeedJournal(ActorOf(channel), channel, sink)
                                .OnPacket(now, stream, packet, feed);
  if (update.book_ready) OnBookReady(now, channel, sink);
}

void FeedListener::OnTimer(TimeNs now, ClientSink& sink) {
  for (const Product channel : {Product::kFuture, Product::kOptions}) {
    FeedJournal(ActorOf(channel), channel, sink)
        .OnTimer(now, feeds_[channel == Product::kFuture ? 0 : 1]);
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
