#include "base/ring.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <thread>
#include <vector>

#include "gtest/gtest.h"

namespace strikeline {
namespace {

std::vector<int> TakeAll(Ring<int>& ring) {
  std::vector<int> taken;
  for (auto items = ring.Front(); !items.empty(); items = ring.Front()) {
    taken.insert(taken.end(), items.begin(), items.end());
    ring.Pop(items.size());
  }
  return taken;
}

TEST(Ring, WrapsAround) {
  Ring<int> ring(8);
  int next = 0;
  // Each round begins three slots after the one before it.
  for (int round = 0; round < 16; ++round) {
    const std::array items = {next, next + 1, next + 2};
    ASSERT_TRUE(ring.TryPush(items));
    EXPECT_EQ(TakeAll(ring), std::vector(items.begin(), items.end()));
    next += 3;
  }
  EXPECT_TRUE(ring.Front().empty());
}

TEST(Ring, TakesAllOrNothing) {
  Ring<int> ring(4);
  EXPECT_TRUE(ring.TryPush(std::array{1, 2, 3}));
  EXPECT_FALSE(ring.TryPush(std::array{4, 5}));
  EXPECT_TRUE(ring.TryPush(4));
  EXPECT_FALSE(ring.TryPush(5));
  EXPECT_FALSE(ring.TryPush(std::array{5, 6, 7, 8, 9}));
  ASSERT_EQ(ring.Front().size(), 4u);
  ring.Pop(1);
  EXPECT_FALSE(ring.TryPush(std::array{5, 6}));
  EXPECT_TRUE(ring.TryPush(5));
  EXPECT_EQ(TakeAll(ring), (std::vector{2, 3, 4, 5}));
}

#ifndef NDEBUG
TEST(RingDeathTest, PopsOnlyWhatFrontHasShown) {
  Ring<int> ring(4);
  ASSERT_TRUE(ring.TryPush(1));
  EXPECT_DEATH(ring.Pop(1), "check failed");
}
#endif

// Both threads run at full speed through a small ring, so that it is often full
// and often empty. Items come in groups, and each group must arrive whole.
TEST(Ring, TransfersInOrder) {
  struct Item {
    std::uint64_t value = 0;
    std::uint64_t square = 0;
    std::uint32_t left_in_group = 0;
    std::uint32_t zero = 0;
  };
  constexpr std::uint64_t kItems = 300'000;
  Ring<Item> ring(64);
  std::thread writer([&ring] {
    std::array<Item, 7> group;
    std::uint64_t value = 0;
    while (value < kItems) {
      const std::size_t size = 1 + value % group.size();
      for (std::size_t i = 0; i < size; ++i) {
        group[i] = {.value = value + i,
                    .square = (value + i) * (value + i),
                    .left_in_group = static_cast<std::uint32_t>(size - 1 - i)};
      }
      while (!ring.TryPush(std::span(group).first(size)))
        std::this_thread::yield();
      value += size;
    }
  });
  std::uint64_t expected = 0;
  std::uint64_t wrong = 0;
  std::uint32_t left = 0;
  // Once the first item of a group is visible, all of it is.
  while (expected < kItems || left > 0) {
    const std::span<const Item> items = ring.Front();
    if (items.empty()) {
      if (left > 0) ++wrong;
      std::this_thread::yield();
    }
    for (const Item& item : items) {
      if (item.value != expected || item.square != expected * expected ||
          (left > 0 && item.left_in_group != left - 1)) {
        ++wrong;
      }
      left = item.left_in_group;
      ++expected;
    }
    ring.Pop(items.size());
  }
  writer.join();
  EXPECT_EQ(wrong, 0u);
  EXPECT_TRUE(ring.Front().empty());
}

}  // namespace
}  // namespace strikeline
