#ifndef STRIKELINE_SIM_MAKER_CLIENT_H_
#define STRIKELINE_SIM_MAKER_CLIENT_H_

#include <cstddef>
#include <memory>
#include <optional>
#include <span>

#include "base/time.h"
#include "base/types.h"
#include "maker/fit_path.h"
#include "maker/hot_path.h"
#include "maker/maker_config.h"
#include "maker/path_messages.h"
#include "pricing/contracts.h"
#include "protocol/feed_messages.h"
#include "sim/sim_client.h"
#include "sim/sim_config.h"

namespace strikeline {

// The market maker as a client of the simulator.
class MakerClient : public SimClient {
 public:
  explicit MakerClient(const SimConfig& config);

  void OnFeedPacket(TimeNs now, Product channel, FeedStream stream,
                    std::span<const std::byte> packet,
                    ClientSink& sink) override;
  void OnTimer(TimeNs now, ClientSink& sink) override;
  [[nodiscard]] TimeNs NextTimer() const override {
    return hot_path_->NextTimer();
  }
  void OnFitTimer(TimeNs now, ClientSink& sink) override;
  [[nodiscard]] TimeNs NextFitTimer() const override {
    return fit_path_->NextTimer();
  }
  void OnSurface(TimeNs now, const SurfaceUpdate& update,
                 ClientSink& sink) override;
  void OnRestart(TimeNs now) override { Start(now); }

  [[nodiscard]] bool wants_connection() const override {
    return hot_path_->wants_connection();
  }
  void OnConnected(TimeNs now, ClientSink& sink) override;
  void OnOrderBytes(TimeNs now, std::span<const std::byte> bytes,
                    ClientSink& sink) override;
  void OnDisconnected(TimeNs now, ClientSink& sink) override;

  [[nodiscard]] std::optional<Belief> BeliefAbout(
      Product channel) const override;
  [[nodiscard]] const HotPath* maker() const override {
    return hot_path_.get();
  }
  [[nodiscard]] const FitPath* fit_path() const override {
    return fit_path_.get();
  }

 private:
  void Start(TimeNs now);

  MakerConfig config_;
  ExchangeRules rules_;
  Contracts contracts_;
  // Never null. A restart makes new ones.
  std::unique_ptr<HotPath> hot_path_;
  std::unique_ptr<FitPath> fit_path_;
};

}  // namespace strikeline

#endif  // STRIKELINE_SIM_MAKER_CLIENT_H_
