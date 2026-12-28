#include "live/live_config.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <functional>
#include <string>
#include <vector>

#include "base/types.h"
#include "protocol/feed_messages.h"

namespace strikeline {
namespace {

using ::testing::HasSubstr;
using ::testing::IsEmpty;

LiveConfig Complete() {
  LiveConfig live;
  live.interface = "10.0.0.1";
  live.feed_address = "239.1.1.1";
  live.feed_port = 30'000;
  live.order_address = "10.0.0.2";
  live.order_port = 31'000;
  return live;
}

std::string ErrorAfter(const std::function<void(LiveConfig&)>& change) {
  LiveConfig live = Complete();
  change(live);
  return CheckLiveConfig(live);
}

TEST(LiveConfig, NeedsEveryAddress) {
  EXPECT_THAT(CheckLiveConfig(Complete()), IsEmpty());
  const std::vector<std::function<void(LiveConfig&)>> changes = {
      [](LiveConfig& live) { live.interface.clear(); },
      [](LiveConfig& live) { live.feed_address.clear(); },
      [](LiveConfig& live) { live.feed_port = 0; },
      [](LiveConfig& live) { live.order_address.clear(); },
      [](LiveConfig& live) { live.order_port = 0; }};
  for (const auto& change : changes)
    EXPECT_THAT(ErrorAfter(change), HasSubstr("[live] needs"));
}

TEST(LiveConfig, BindsAllThreadsToDifferentProcessorsOrNone) {
  const auto error_with = [](int hot, int fit, int record, int world) {
    return ErrorAfter([&](LiveConfig& live) {
      live.cpu_hot = hot;
      live.cpu_fit = fit;
      live.cpu_record = record;
      live.cpu_world = world;
    });
  };
  EXPECT_THAT(error_with(0, 1, 2, 3), IsEmpty());
  EXPECT_THAT(error_with(0, 1, 2, 0), HasSubstr("must be different"));
  EXPECT_THAT(error_with(2, 2, 2, 2), HasSubstr("must be different"));
  EXPECT_THAT(error_with(0, 1, 2, -1), HasSubstr("belong together"));
}

TEST(LiveConfig, GivesTheStreamsConsecutivePorts) {
  int port = 30'000;
  for (const Product channel : {Product::kFuture, Product::kOptions}) {
    for (const FeedStream stream :
         {FeedStream::kLineA, FeedStream::kLineB, FeedStream::kSnapshot})
      EXPECT_EQ(PortOf(Complete(), channel, stream), port++);
  }
}

}  // namespace
}  // namespace strikeline
