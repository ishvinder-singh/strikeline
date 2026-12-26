#ifndef STRIKELINE_TESTS_LIVE_LOGGING_CLIENT_H_
#define STRIKELINE_TESTS_LIVE_LOGGING_CLIENT_H_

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
#include "journal/records.h"
#include "live/logged_fit_path.h"
#include "live/logged_hot_path.h"
#include "live/wire_log.h"
#include "maker/hot_path.h"
#include "maker/maker_config.h"
#include "maker/path_messages.h"
#include "pricing/contracts.h"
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
    if (channel == Product::kOptions) {
      fit_path_->OnFeedPacket(now, stream, packet, sink);
      Drain();
      return;
    }
    HotSink hot_sink(now, sink, *fit_path_, lacks_room);
    maker_->OnFeedPacket(now, stream, packet, hot_sink);
    Drain();
  }
  void OnTimer(TimeNs now, ClientSink& sink) override {
    HotSink hot_sink(now, sink, *fit_path_, lacks_room);
    maker_->OnTimer(now, hot_sink);
    Drain();
  }
  [[nodiscard]] TimeNs NextTimer() const override {
    return maker()->NextTimer();
  }
  void OnFitTimer(TimeNs now, ClientSink& sink) override {
    fit_path_->OnTimer(now, sink);
    Drain();
  }
  [[nodiscard]] TimeNs NextFitTimer() const override {
    return fit_path_->fit_path().NextTimer();
  }
  void OnSurface(TimeNs now, const SurfaceUpdate& update,
                 ClientSink& sink) override {
    HotSink hot_sink(now, sink, *fit_path_, lacks_room);
    maker_->OnSurface(now, update, hot_sink);
    Drain();
  }
  [[nodiscard]] bool wants_connection() const override {
    return maker()->wants_connection();
  }
  void OnConnected(TimeNs now, ClientSink& sink) override {
    HotSink hot_sink(now, sink, *fit_path_, lacks_room);
    maker_->OnConnected(now, hot_sink);
    Drain();
  }
  void OnOrderBytes(TimeNs now, std::span<const std::byte> bytes,
                    ClientSink& sink) override {
    HotSink hot_sink(now, sink, *fit_path_, lacks_room);
    maker_->OnOrderBytes(now, bytes, hot_sink);
    Drain();
  }
  void OnDisconnected(TimeNs now, ClientSink& sink) override {
    HotSink hot_sink(now, sink, *fit_path_, lacks_room);
    maker_->OnDisconnected(now, hot_sink);
    Drain();
  }
  [[nodiscard]] std::optional<Belief> BeliefAbout(
      Product channel) const override {
    const FeedHandler& feed = channel == Product::kFuture
                                  ? maker()->feed()
                                  : fit_path_->fit_path().feed();
    if (feed.state() != FeedState::kInSync) return std::nullopt;
    return Belief{
        .last_packet = {.epoch = feed.epoch(), .seq = feed.next_seq() - 1},
        .book = &feed.book()};
  }
  [[nodiscard]] const HotPath* maker() const override {
    return &maker_->hot_path();
  }
  [[nodiscard]] const FitPath* fit_path() const override {
    return &fit_path_->fit_path();
  }

  // A fifth of the time, there is no room to tell the fit path of orders.
  bool lacks_room = false;

  // Of all processes, one after the other.
  using Logs = std::vector<std::vector<std::byte>>;
  [[nodiscard]] const Logs& hot_logs() const { return hot_logs_; }
  [[nodiscard]] const Logs& fit_logs() const { return fit_logs_; }

 private:
  // The fit path learns of the orders of the hot path at once if there is room.
  class HotSink {
   public:
    HotSink(TimeNs now, ClientSink& sink, LoggedFitPath& fit_path,
            bool lacks_room)
        : now_(now),
          sink_(sink),
          fit_path_(fit_path),
          has_room_(!lacks_room || now / (100 * kMillisecond) % 5 != 4) {}
    void Send(std::span<const std::byte> message) { sink_.Send(message); }
    static void SendNow() {}  // each message leaves at once
    void CloseConnection() { sink_.CloseConnection(); }
    bool SendOwnOrders(const OwnOrders& orders) {
      if (has_room_) fit_path_.OnOwnOrders(now_, orders);
      fit_path_.SetOwnOrdersMissing(now_, !has_room_);
      return has_room_;
    }
    void LoseOwnOrders() { fit_path_.SetOwnOrdersMissing(now_, true); }
    void Journal(const Record& record) { sink_.Journal(record); }

   private:
    TimeNs now_;
    ClientSink& sink_;
    LoggedFitPath& fit_path_;
    bool has_room_;
  };

  void Start(TimeNs now) {
    hot_logs_.emplace_back();
    fit_logs_.emplace_back();
    hot_log_ = std::make_unique<WireLog>(hot_ring_);
    fit_log_ = std::make_unique<WireLog>(fit_ring_);
    const ExchangeRules rules = MakeExchangeRules(config_.world);
    maker_ = std::make_unique<LoggedHotPath>(config_.maker, rules, contracts_,
                                             now, *hot_log_);
    fit_path_ = std::make_unique<LoggedFitPath>(config_.maker, rules,
                                                contracts_, now, *fit_log_);
    Drain();
  }
  void Drain() {
    Drain(hot_ring_, hot_logs_.back());
    Drain(fit_ring_, fit_logs_.back());
  }
  static void Drain(Ring<WireCell>& ring, std::vector<std::byte>& log) {
    for (auto cells = ring.Front(); !cells.empty(); cells = ring.Front()) {
      const auto bytes = std::as_bytes(cells);
      log.insert(log.end(), bytes.begin(), bytes.end());
      ring.Pop(cells.size());
    }
  }

  SimConfig config_;
  Contracts contracts_{MakeContracts(config_.world)};
  Ring<WireCell> hot_ring_{std::size_t{1} << 16};
  Ring<WireCell> fit_ring_{std::size_t{1} << 16};
  Logs hot_logs_;
  Logs fit_logs_;
  std::unique_ptr<WireLog> hot_log_;
  std::unique_ptr<WireLog> fit_log_;
  std::unique_ptr<LoggedHotPath> maker_;
  std::unique_ptr<LoggedFitPath> fit_path_;
};

}  // namespace strikeline

#endif  // STRIKELINE_TESTS_LIVE_LOGGING_CLIENT_H_
