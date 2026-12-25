#include "sim/maker_client.h"

#include <algorithm>
#include <cstddef>
#include <memory>
#include <optional>
#include <span>

#include "base/time.h"
#include "base/types.h"
#include "feed/feed_handler.h"
#include "journal/records.h"
#include "maker/feed_journal.h"
#include "maker/hot_path.h"
#include "pricing/vol_surface.h"
#include "protocol/feed_messages.h"
#include "sim/sim_client.h"
#include "sim/sim_config.h"
#include "world/world_config.h"

namespace strikeline {

MakerClient::MakerClient(const SimConfig& config)
    : config_(config.maker),
      rules_(MakeExchangeRules(config.world)),
      contracts_(MakeContracts(config.world)) {
  Start(0);
}

void MakerClient::Start(TimeNs now) {
  hot_path_ = std::make_unique<HotPath>(config_, rules_, contracts_, now);
  options_feed_ = std::make_unique<FeedHandler>(
      FeedHandlerConfig{
          .channel = Product::kOptions,
          .option_count = contracts_.option_count(),
          .silence_limit = config_.silence_limit * rules_.heartbeat_interval},
      now);
}

void MakerClient::OnFeedPacket(TimeNs now, Product channel, FeedStream stream,
                               std::span<const std::byte> packet,
                               ClientSink& sink) {
  if (channel == Product::kFuture) {
    hot_path_->OnFeedPacket(now, stream, packet, sink);
  } else {
    FeedJournal(Actor::kFitPath, channel, sink)
        .OnPacket(now, stream, packet, *options_feed_);
  }
}

void MakerClient::OnTimer(TimeNs now, ClientSink& sink) {
  if (hot_path_->NextTimer() <= now) hot_path_->OnTimer(now, sink);
  FeedJournal(Actor::kFitPath, Product::kOptions, sink)
      .OnTimer(now, *options_feed_);
}

TimeNs MakerClient::NextTimer() const {
  return std::min(hot_path_->NextTimer(), options_feed_->NextTimer());
}

void MakerClient::OnSurface(TimeNs now, const VolSurface& surface,
                            ClientSink& sink) {
  hot_path_->OnSurface(now, surface, sink);
}

void MakerClient::OnConnected(TimeNs now, ClientSink& sink) {
  hot_path_->OnConnected(now, sink);
}

void MakerClient::OnOrderBytes(TimeNs now, std::span<const std::byte> bytes,
                               ClientSink& sink) {
  hot_path_->OnOrderBytes(now, bytes, sink);
}

void MakerClient::OnDisconnected(TimeNs now, ClientSink& sink) {
  hot_path_->OnDisconnected(now, sink);
}

std::optional<SimClient::Belief> MakerClient::BeliefAbout(
    Product channel) const {
  const FeedHandler& feed =
      channel == Product::kFuture ? hot_path_->feed() : *options_feed_;
  if (feed.state() != FeedState::kInSync) return std::nullopt;
  return Belief{
      .last_packet = {.epoch = feed.epoch(), .seq = feed.next_seq() - 1},
      .book = &feed.book()};
}

}  // namespace strikeline
