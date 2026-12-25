#ifndef STRIKELINE_TESTS_LIVE_LOGGING_CLIENT_H_
#define STRIKELINE_TESTS_LIVE_LOGGING_CLIENT_H_

#include <algorithm>
#include <cstddef>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "base/ring.h"
#include "base/time.h"
#include "base/types.h"
#include "feed/feed_handler.h"
#include "live/logged_hot_path.h"
#include "live/wire_log.h"
#include "maker/hot_path.h"
#include "pricing/contracts.h"
#include "pricing/vol_surface.h"
#include "protocol/feed_messages.h"
#include "sim/sim_client.h"
#include "sim/sim_config.h"
#include "world/world_config.h"

namespace strikeline {

// A market maker in the simulator that logs its input and output. Each process
// has a log of its own.
class LoggingClient final : public SimClient {
 public:
  explicit LoggingClient(SimConfig config) : config_(std::move(config)) {
    Start(0);
  }

  void OnRestart(TimeNs now) override { Start(now); }
  void OnFeedPacket(TimeNs now, Product channel, FeedStream stream,
                    std::span<const std::byte> packet,
                    ClientSink& sink) override {
    if (channel == Product::kFuture) {
      maker_->OnFeedPacket(now, stream, packet, sink);
    } else {
      options_feed_->OnPacket(now, stream, packet);
    }
    Drain();
  }
  void OnTimer(TimeNs now, ClientSink& sink) override {
    if (maker()->NextTimer() <= now) maker_->OnTimer(now, sink);
    options_feed_->OnTimer(now);
    Drain();
  }
  [[nodiscard]] TimeNs NextTimer() const override {
    return std::min(maker()->NextTimer(), options_feed_->NextTimer());
  }
  void OnSurface(TimeNs now, const VolSurface& surface,
                 ClientSink& sink) override {
    maker_->OnSurface(now, surface, sink);
    Drain();
  }
  [[nodiscard]] bool wants_connection() const override {
    return maker()->wants_connection();
  }
  void OnConnected(TimeNs now, ClientSink& sink) override {
    maker_->OnConnected(now, sink);
    Drain();
  }
  void OnOrderBytes(TimeNs now, std::span<const std::byte> bytes,
                    ClientSink& sink) override {
    maker_->OnOrderBytes(now, bytes, sink);
    Drain();
  }
  void OnDisconnected(TimeNs now, ClientSink& sink) override {
    maker_->OnDisconnected(now, sink);
    Drain();
  }
  [[nodiscard]] std::optional<Belief> BeliefAbout(
      Product channel) const override {
    const FeedHandler& feed =
        channel == Product::kFuture ? maker()->feed() : *options_feed_;
    if (feed.state() != FeedState::kInSync) return std::nullopt;
    return Belief{
        .last_packet = {.epoch = feed.epoch(), .seq = feed.next_seq() - 1},
        .book = &feed.book()};
  }
  [[nodiscard]] const HotPath* maker() const override {
    return &maker_->hot_path();
  }

  [[nodiscard]] const std::vector<std::vector<std::byte>>& logs() const {
    return logs_;
  }

 private:
  void Start(TimeNs now) {
    logs_.emplace_back();
    log_ = std::make_unique<WireLog>(ring_);
    maker_ = std::make_unique<LoggedHotPath>(config_.maker,
                                             MakeExchangeRules(config_.world),
                                             contracts_, now, *log_);
    options_feed_ = std::make_unique<FeedHandler>(
        FeedHandlerConfig{.channel = Product::kOptions,
                          .option_count = contracts_.option_count(),
                          .silence_limit = config_.maker.silence_limit *
                                           config_.world.heartbeat_interval},
        now);
    Drain();
  }
  void Drain() {
    for (auto cells = ring_.Front(); !cells.empty(); cells = ring_.Front()) {
      const auto bytes = std::as_bytes(cells);
      logs_.back().insert(logs_.back().end(), bytes.begin(), bytes.end());
      ring_.Pop(cells.size());
    }
  }

  SimConfig config_;
  Contracts contracts_{MakeContracts(config_.world)};
  Ring<WireCell> ring_{std::size_t{1} << 16};
  std::vector<std::vector<std::byte>> logs_;
  std::unique_ptr<WireLog> log_;
  std::unique_ptr<LoggedHotPath> maker_;
  std::unique_ptr<FeedHandler> options_feed_;
};

}  // namespace strikeline

#endif  // STRIKELINE_TESTS_LIVE_LOGGING_CLIENT_H_
