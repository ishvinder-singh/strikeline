#ifndef STRIKELINE_TESTS_SIM_FEED_LISTENER_H_
#define STRIKELINE_TESTS_SIM_FEED_LISTENER_H_

#include <array>
#include <cstddef>
#include <optional>
#include <span>

#include "base/time.h"
#include "base/types.h"
#include "feed/feed_handler.h"
#include "protocol/feed_messages.h"
#include "sim/sim_client.h"
#include "sim/sim_config.h"

namespace strikeline {

// A client that keeps both order books and journals what happens to them.
class FeedListener : public SimClient {
 public:
  explicit FeedListener(const SimConfig& config);

  void OnFeedPacket(TimeNs now, Product channel, FeedStream stream,
                    std::span<const std::byte> packet,
                    ClientSink& sink) override;
  void OnTimer(TimeNs now, ClientSink& sink) override;
  [[nodiscard]] TimeNs NextTimer() const override;
  void OnRestart(TimeNs now) override;
  [[nodiscard]] std::optional<Belief> BeliefAbout(
      Product channel) const override;

  [[nodiscard]] const FeedHandler& feed(Product channel) const {
    return feeds_[channel == Product::kFuture ? 0 : 1];
  }

 protected:
  // The book of a channel is at the end of a transaction.
  virtual void OnBookReady(TimeNs /*now*/, Product /*channel*/,
                           ClientSink& /*sink*/) {}

 private:
  std::array<FeedHandlerConfig, 2> configs_;
  std::array<FeedHandler, 2> feeds_;
};

}  // namespace strikeline

#endif  // STRIKELINE_TESTS_SIM_FEED_LISTENER_H_
