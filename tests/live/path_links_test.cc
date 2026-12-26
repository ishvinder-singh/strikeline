#include "live/path_links.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <thread>
#include <vector>

#include "base/types.h"
#include "journal/records.h"
#include "live/recorder.h"
#include "maker/path_messages.h"

namespace strikeline {
namespace {

using ::testing::ElementsAre;

TEST(Ring, OverflowPolicies) {
  // A record without room is lost, and leaves a hole in the numbers.
  JournalRing journal(2);
  for (std::uint32_t i = 1; i <= 3; ++i)
    journal.Write(MakeRecord(i, Actor::kFitPath, EpochStarted{.epoch = i}));
  EXPECT_EQ(journal.dropped(), 1u);
  journal.ring().Pop(journal.ring().Front().size());
  journal.Write(MakeRecord(4, Actor::kFitPath, EpochStarted{.epoch = 4}));
  EXPECT_EQ(journal.ring().Front()[0].number, 4u);

  PathLinks links;
  // The hot path gets the newest surface for which there was room.
  EXPECT_FALSE(links.TakeSurface());
  for (int i = 1; i <= PathLinks::kSurfaces + 5; ++i)
    links.SendSurface({.surface = {.factor = static_cast<double>(i)}});
  EXPECT_EQ(links.TakeSurface(),
            (SurfaceUpdate{.surface = {.factor = PathLinks::kSurfaces}}));
  EXPECT_FALSE(links.TakeSurface());
  links.SendSurface({.surface = {.factor = 0.5}});
  EXPECT_EQ(links.TakeSurface(), (SurfaceUpdate{.surface = {.factor = 0.5}}));

  // The fit path hears whether orders are missing, together with those before.
  // At first, the hot path has not logged on.
  EXPECT_TRUE(links.TakeOwnOrders([](const OwnOrders&) {}));
  std::vector<OrderId> taken;
  const auto take = [&](const OwnOrders& orders) {
    taken.push_back(orders.first);
  };
  const auto range = [](OrderId id) {
    return OwnOrders{.first = id, .last = id};
  };
  for (OrderId id = 1; id <= PathLinks::kOwnOrders; ++id)
    ASSERT_TRUE(links.SendOwnOrders(range(id)));
  EXPECT_FALSE(links.SendOwnOrders(range(5'000)));
  EXPECT_TRUE(links.TakeOwnOrders(take));
  EXPECT_EQ(taken.size(), std::size_t{PathLinks::kOwnOrders});
  taken.clear();
  EXPECT_TRUE(links.TakeOwnOrders(take));
  EXPECT_TRUE(links.SendOwnOrders(range(5'000)));
  EXPECT_FALSE(links.TakeOwnOrders(take));
  EXPECT_THAT(taken, ElementsAre(5'000));
}

TEST(Ring, LostOrdersAreMissingUntilTheNextNews) {
  PathLinks links;
  const auto ignore = [](const OwnOrders&) {};
  ASSERT_TRUE(links.SendOwnOrders({}));
  EXPECT_FALSE(links.TakeOwnOrders(ignore));
  links.LoseOwnOrders();
  EXPECT_TRUE(links.TakeOwnOrders(ignore));
  EXPECT_TRUE(links.TakeOwnOrders(ignore));
  ASSERT_TRUE(links.SendOwnOrders({}));
  EXPECT_FALSE(links.TakeOwnOrders(ignore));
}

// Whenever the fit path hears that nothing is missing, it must know all orders
// for which there was no room before it asked.
TEST(Ring, TellsOfOrdersBeforeNothingIsMissing) {
  constexpr OrderId kOrders = 4'000'000;
  PathLinks links;
  std::atomic<OrderId> refused = 0;
  std::atomic<bool> is_done = false;
  std::thread hot_path([&] {
    std::optional<OwnOrders> untold;
    for (OrderId id = 1; id <= kOrders || untold; ++id) {
      if (!untold) untold = {.first = id};
      untold->last = id;
      if (links.SendOwnOrders(*untold)) {
        untold.reset();
      } else {
        refused.store(id, std::memory_order_release);
      }
    }
    is_done.store(true, std::memory_order_release);
  });
  OrderId last = 0;
  int errors = 0;
  for (bool is_last = false; !is_last;) {
    // The ring is full most of the time.
    while (refused.load(std::memory_order_acquire) <= last && !is_last)
      is_last = is_done.load(std::memory_order_acquire);
    const OrderId known = refused.load(std::memory_order_acquire);
    const bool are_missing = links.TakeOwnOrders([&](const OwnOrders& orders) {
      if (orders.first != last + 1) ++errors;
      last = orders.last;
    });
    if (!are_missing && last < known) ++errors;
  }
  hot_path.join();
  EXPECT_EQ(errors, 0);
  EXPECT_GE(last, kOrders);
}

}  // namespace
}  // namespace strikeline
