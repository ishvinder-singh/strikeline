#include "book/order_book.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <set>
#include <utility>
#include <vector>

#include "base/random.h"
#include "base/types.h"
#include "book/order_index.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tests/reference/reference_book.h"
#include "tests/seeds.h"

namespace strikeline {
namespace {

std::vector<Order> AllOrders(const OrderBook& book) {
  std::vector<Order> orders;
  book.ForEachOrder([&orders](const Order& order) { orders.push_back(order); });
  return orders;
}

Order Bid(OrderId id, std::int32_t price, Qty qty) {
  return {.id = id,
          .instrument = 1,
          .side = Side::kBid,
          .price = Price(price),
          .qty = qty};
}

Order Ask(OrderId id, std::int32_t price, Qty qty) {
  return {.id = id,
          .instrument = 1,
          .side = Side::kAsk,
          .price = Price(price),
          .qty = qty};
}

TEST(Book, KeepsPriceThenTimePriority) {
  OrderBook book(1, 1);
  for (const Order& order : {Ask(1, 110, 5), Bid(2, 90, 5), Bid(3, 100, 5),
                             Bid(4, 90, 5), Ask(5, 105, 5), Bid(6, 100, 5)}) {
    ASSERT_EQ(book.Add(order), BookError::kNone);
  }
  EXPECT_THAT(
      AllOrders(book),
      testing::ElementsAre(Bid(3, 100, 5), Bid(6, 100, 5), Bid(2, 90, 5),
                           Bid(4, 90, 5), Ask(5, 105, 5), Ask(1, 110, 5)));

  EXPECT_EQ(book.Reduce(3, 1), BookError::kNone);
  EXPECT_EQ(book.order(book.Front(1, Side::kBid)), Bid(3, 100, 1));
  EXPECT_EQ(book.Execute(3, 1), BookError::kNone);
  EXPECT_EQ(book.order(book.Front(1, Side::kBid)), Bid(6, 100, 5));
  EXPECT_EQ(book.Delete(6), BookError::kNone);
  EXPECT_EQ(book.order(book.Front(1, Side::kBid)), Bid(2, 90, 5));
  EXPECT_EQ(book.Levels(1, Side::kBid).size(), 1u);
  EXPECT_EQ(book.Levels(1, Side::kBid)[0].qty, 10);
}

TEST(Book, InvalidOperationsAreCounted) {
  OrderBook book(1, 2, 3);
  ASSERT_EQ(book.Add(Bid(1, 100, 10)), BookError::kNone);
  const std::uint64_t digest = book.Digest();

  EXPECT_EQ(book.Add({.id = 2, .instrument = 0, .qty = 1}),
            BookError::kUnknownInstrument);
  EXPECT_EQ(book.Add({.id = 2, .instrument = 3, .qty = 1}),
            BookError::kUnknownInstrument);
  EXPECT_EQ(book.Add(Bid(1, 90, 5)), BookError::kRepeatedId);
  EXPECT_EQ(book.Add(Bid(2, 90, 0)), BookError::kBadQuantity);
  EXPECT_EQ(book.Add(Bid(2, 90, -1)), BookError::kBadQuantity);
  EXPECT_EQ(book.Reduce(2, 1), BookError::kUnknownId);
  EXPECT_EQ(book.Reduce(1, 0), BookError::kBadQuantity);
  EXPECT_EQ(book.Reduce(1, 11), BookError::kBadQuantity);
  EXPECT_EQ(book.Execute(2, 1), BookError::kUnknownId);
  EXPECT_EQ(book.Execute(1, 0), BookError::kBadQuantity);
  EXPECT_EQ(book.Execute(1, 11), BookError::kBadQuantity);
  EXPECT_EQ(book.Delete(2), BookError::kUnknownId);
  EXPECT_EQ(book.Digest(), digest);

  EXPECT_EQ(book.errors(BookError::kUnknownInstrument), 2u);
  EXPECT_EQ(book.errors(BookError::kRepeatedId), 1u);
  EXPECT_EQ(book.errors(BookError::kUnknownId), 3u);
  EXPECT_EQ(book.errors(BookError::kBadQuantity), 6u);

  ASSERT_EQ(book.Add(Bid(2, 100, 1)), BookError::kNone);
  ASSERT_EQ(book.Add(Bid(3, 100, 1)), BookError::kNone);
  EXPECT_FALSE(book.HasRoom(1, Side::kBid, Price(100)));
  EXPECT_EQ(book.Add(Bid(4, 100, 1)), BookError::kTooManyOrders);
  EXPECT_EQ(book.errors(BookError::kTooManyOrders), 1u);
}

TEST(Book, LimitsTheLevelsOfOneSide) {
  OrderBook book(1, 1);
  for (std::int32_t i = 1; i <= 64; ++i) {
    ASSERT_TRUE(book.HasRoom(1, Side::kAsk, Price(10 * i)));
    ASSERT_EQ(book.Add(Ask(static_cast<OrderId>(i), 10 * i, 1)),
              BookError::kNone);
  }
  EXPECT_FALSE(book.HasRoom(1, Side::kAsk, Price(5)));
  EXPECT_EQ(book.Add(Ask(65, 5, 1)), BookError::kTooManyLevels);
  // A level that exists takes more orders, and the other side is not full.
  EXPECT_TRUE(book.HasRoom(1, Side::kAsk, Price(640)));
  EXPECT_EQ(book.Add(Ask(66, 640, 1)), BookError::kNone);
  EXPECT_TRUE(book.HasRoom(1, Side::kBid, Price(5)));
  EXPECT_EQ(book.Delete(1), BookError::kNone);
  EXPECT_EQ(book.Add(Ask(67, 5, 1)), BookError::kNone);
}

// The expected values come from a separate model in Python, which runs a small
// market from beginning to end.
TEST(Book, DigestMatchesGolden) {
  EXPECT_EQ(OrderBook(1, 1).Digest(), 0xcbf29ce484222325u);

  OrderBook future(kFutureId, 1);
  // The digest must not depend on the sequence of the operations.
  ASSERT_EQ(
      future.Add(
          {.id = 31, .side = Side::kAsk, .price = Price(498'550), .qty = 100}),
      BookError::kNone);
  ASSERT_EQ(future.Add({.id = 30, .price = Price(498'500), .qty = 100}),
            BookError::kNone);
  EXPECT_EQ(future.Digest(), 0x37574ac0a3915785u);

  const std::vector<std::pair<std::int32_t, std::int32_t>> quotes = {
      {12'020, 12'150}, {8'490, 8'620}, {9'490, 9'620},
      {10'970, 11'100}, {7'350, 7'480}, {13'820, 13'950}};
  OrderBook options(1, 6);
  OrderId id = 36;
  InstrumentId instrument = 1;
  for (const auto& [bid, ask] : quotes) {
    for (const Side side : kSides) {
      ASSERT_EQ(options.Add({.id = id++,
                             .instrument = instrument,
                             .side = side,
                             .price = Price(side == Side::kBid ? bid : ask),
                             .qty = 10}),
                BookError::kNone);
    }
    ++instrument;
  }
  EXPECT_EQ(options.Digest(), 0x00b3f85e5a1b6557u);
}

TEST(Book, SurvivesCollisions) {
  constexpr std::size_t kEntries = 64;
  OrderIndex index(kEntries);
  // The table has 128 places. All IDs have their home in the last four, so
  // every search and every deletion goes around the end of the table.
  std::vector<OrderId> ids;
  for (OrderId id = 0; ids.size() < 2 * kEntries; ++id)
    if (index.Home(id) >= 124) ids.push_back(id);

  Random random(1, 0, 0);
  std::map<OrderId, std::uint32_t> expected;
  std::size_t largest = 0;
  for (std::uint32_t step = 0; step < 20'000; ++step) {
    const OrderId id =
        ids[static_cast<std::size_t>(random.Index(std::ssize(ids)))];
    // Phases of growth and decline, so that the table is full now and then.
    const bool grow = random.Index(100) < (step / 1'000 % 2 == 0 ? 80 : 20);
    if (expected.contains(id)) {
      if (!grow) {
        index.Erase(id);
        expected.erase(id);
      }
    } else if (grow && expected.size() < kEntries) {
      index.Insert(id, step);
      expected[id] = step;
    }
    largest = std::max(largest, expected.size());
    for (const OrderId known : ids) {
      const auto found = expected.find(known);
      ASSERT_EQ(index.Find(known),
                found == expected.end() ? OrderIndex::kNone : found->second);
    }
  }
  EXPECT_EQ(largest, kEntries);
}

// Random operations on both books. More than half are invalid.
class BookDriver {
 public:
  // Every fourth seed sends most orders to one side with many prices, which
  // reaches the limit of levels. The others spread them and use few prices,
  // which makes long queues.
  explicit BookDriver(std::uint64_t seed)
      : random_(seed, 0, 0),
        one_side_(seed % 4 == 0),
        book_(1, 3, kOrders),
        reference_(1, 3, kOrders) {}

  void Step() {
    const std::int64_t choice = random_.Index(100);
    if (choice < 50) {
      const bool spread = !one_side_ || random_.Index(10) == 0;
      const Order order{
          .id = random_.Index(20) == 0 ? AnyId() : next_id_++,
          .instrument = static_cast<InstrumentId>(
              random_.Index(30) == 0 ? random_.Index(6)
                                     : 1 + random_.Index(spread ? 3 : 1)),
          .side = random_.Index(spread ? 2 : 1) == 0 ? Side::kBid : Side::kAsk,
          .price = Price(
              static_cast<std::int32_t>(random_.Index(one_side_ ? 200 : 8))),
          .qty = static_cast<Qty>(random_.Index(20)) - 1};
      Compare(book_.Add(order), reference_.Add(order));
    } else if (choice < 65) {
      const OrderId id = AnyId();
      const Qty qty = static_cast<Qty>(random_.Index(20)) - 1;
      Compare(book_.Reduce(id, qty), reference_.Reduce(id, qty));
    } else if (choice < 80) {
      const OrderId id = AnyId();
      const Qty qty = static_cast<Qty>(random_.Index(20)) - 1;
      Compare(book_.Execute(id, qty), reference_.Execute(id, qty));
    } else if (choice < 99 || random_.Index(20) != 0) {
      const OrderId id = AnyId();
      Compare(book_.Delete(id), reference_.Delete(id));
    } else {
      book_.Clear();
      reference_.Clear();
    }
    CompareOrders();
  }

  // Which errors occurred, over all seeds.
  static std::set<BookError>& seen() {
    static std::set<BookError> errors;
    return errors;
  }

 private:
  static constexpr std::size_t kOrders = 200;

  // One of the latest 300 IDs. About 40% of these orders still rest.
  OrderId AnyId() {
    const OrderId newest = next_id_ + 2;
    const auto back = static_cast<OrderId>(random_.Index(300));
    return newest > back ? newest - back : 0;
  }

  static void Compare(BookError actual, BookError expected) {
    ASSERT_EQ(actual, expected);
    seen().insert(actual);
  }

  void CompareOrders() {
    std::vector<Order> expected;
    for (InstrumentId instrument = 1; instrument <= 3; ++instrument) {
      for (const Side side : kSides) {
        const std::vector<Order> orders = reference_.Orders(instrument, side);
        expected.insert(expected.end(), orders.begin(), orders.end());

        const OrderBook::Slot front = book_.Front(instrument, side);
        ASSERT_EQ(front == OrderBook::kNoSlot, orders.empty());
        if (!orders.empty()) {
          ASSERT_EQ(book_.order(front), orders.front());
        }
        // Each level must hold the next orders of the reference.
        std::size_t next = 0;
        const auto levels = book_.Levels(instrument, side);
        for (std::size_t i = levels.size(); i > 0; --i) {
          std::int64_t total = 0;
          for (; next < orders.size() &&
                 orders[next].price == levels[i - 1].price;
               ++next) {
            total += orders[next].qty;
          }
          ASSERT_EQ(levels[i - 1].qty, total);
        }
        ASSERT_EQ(next, orders.size());
      }
    }
    ASSERT_EQ(AllOrders(book_), expected);
    ASSERT_EQ(book_.order_count(), expected.size());
    for (std::size_t i = 0; i < kBookErrorCount; ++i) {
      const auto error = static_cast<BookError>(i);
      ASSERT_EQ(book_.errors(error), reference_.errors(error));
    }
  }

  Random random_;
  bool one_side_;
  OrderBook book_;
  ReferenceBook reference_;
  OrderId next_id_ = 1;
};

TEST(BookVsReference, AgreesAfterEveryOperation) {
  BookDriver::seen().clear();
  const bool all = ForEachSeed(200, [](std::uint64_t seed) {
    BookDriver driver(seed);
    for (int i = 0; i < 1'000 && !testing::Test::HasFailure(); ++i)
      driver.Step();
  });
  if (all) {
    EXPECT_EQ(BookDriver::seen().size(), kBookErrorCount);
  }
}

}  // namespace
}  // namespace strikeline
