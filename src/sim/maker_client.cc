#include "sim/maker_client.h"

#include <cstddef>
#include <memory>
#include <optional>
#include <span>

#include "base/time.h"
#include "base/types.h"
#include "feed/feed_handler.h"
#include "journal/records.h"
#include "maker/fit_path.h"
#include "maker/hot_path.h"
#include "maker/path_messages.h"
#include "protocol/feed_messages.h"
#include "sim/sim_client.h"
#include "sim/sim_config.h"
#include "world/world_config.h"

namespace strikeline {
namespace {

class HotSink {
 public:
  HotSink(TimeNs now, ClientSink& sink, FitPath& fit_path)
      : now_(now), sink_(sink), fit_path_(fit_path) {}
  void Send(std::span<const std::byte> message) { sink_.Send(message); }
  static void SendNow() {}  // each message leaves at once
  void CloseConnection() { sink_.CloseConnection(); }
  bool SendOwnOrders(const OwnOrders& orders) {
    fit_path_.OnOwnOrders(orders);
    fit_path_.SetOwnOrdersMissing(now_, false);
    return true;
  }
  void LoseOwnOrders() { fit_path_.SetOwnOrdersMissing(now_, true); }
  void Journal(const Record& record) { sink_.Journal(record); }

 private:
  TimeNs now_;
  ClientSink& sink_;
  FitPath& fit_path_;
};

}  // namespace

MakerClient::MakerClient(const SimConfig& config)
    : config_(config.maker),
      rules_(MakeExchangeRules(config.world)),
      contracts_(MakeContracts(config.world)) {
  Start(0);
}

void MakerClient::Start(TimeNs now) {
  hot_path_ = std::make_unique<HotPath>(config_, rules_, contracts_, now);
  fit_path_ = std::make_unique<FitPath>(config_, rules_, contracts_, now);
}

void MakerClient::OnFeedPacket(TimeNs now, Product channel, FeedStream stream,
                               std::span<const std::byte> packet,
                               ClientSink& sink) {
  if (channel == Product::kOptions) {
    fit_path_->OnFeedPacket(now, stream, packet, sink);
    return;
  }
  HotSink hot_sink(now, sink, *fit_path_);
  hot_path_->OnFeedPacket(now, stream, packet, hot_sink);
}

void MakerClient::OnTimer(TimeNs now, ClientSink& sink) {
  HotSink hot_sink(now, sink, *fit_path_);
  hot_path_->OnTimer(now, hot_sink);
}

void MakerClient::OnFitTimer(TimeNs now, ClientSink& sink) {
  fit_path_->OnTimer(now, sink);
}

void MakerClient::OnSurface(TimeNs now, const SurfaceUpdate& update,
                            ClientSink& sink) {
  HotSink hot_sink(now, sink, *fit_path_);
  hot_path_->OnSurface(now, update, hot_sink);
}

void MakerClient::OnConnected(TimeNs now, ClientSink& sink) {
  HotSink hot_sink(now, sink, *fit_path_);
  hot_path_->OnConnected(now, hot_sink);
}

void MakerClient::OnOrderBytes(TimeNs now, std::span<const std::byte> bytes,
                               ClientSink& sink) {
  HotSink hot_sink(now, sink, *fit_path_);
  hot_path_->OnOrderBytes(now, bytes, hot_sink);
}

void MakerClient::OnDisconnected(TimeNs now, ClientSink& sink) {
  HotSink hot_sink(now, sink, *fit_path_);
  hot_path_->OnDisconnected(now, hot_sink);
}

std::optional<SimClient::Belief> MakerClient::BeliefAbout(
    Product channel) const {
  const FeedHandler& feed =
      channel == Product::kFuture ? hot_path_->feed() : fit_path_->feed();
  if (feed.state() != FeedState::kInSync) return std::nullopt;
  return Belief{
      .last_packet = {.epoch = feed.epoch(), .seq = feed.next_seq() - 1},
      .book = &feed.book()};
}

}  // namespace strikeline
