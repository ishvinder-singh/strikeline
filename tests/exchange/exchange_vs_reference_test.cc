#include <array>
#include <cstddef>
#include <cstdint>
#include <set>
#include <string>
#include <vector>

#include "base/random.h"
#include "base/time.h"
#include "base/types.h"
#include "exchange/exchange_config.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "protocol/order_messages.h"
#include "tests/exchange/test_market.h"
#include "tests/reference/reference_exchange.h"
#include "tests/seeds.h"

namespace strikeline {
namespace {

constexpr std::array<ParticipantId, 3> kClients = {kAnna, kBen, kCarla};
constexpr std::int64_t kOptionCount = 3;

// Sends the same random requests to the exchange and to the reference, and
// compares all messages, all feed transactions and both books after each.
class Driver {
 public:
  // `seen` collects the reject reasons, quote statuses and reasons for the end
  // of an order.
  Driver(std::uint64_t seed, std::set<std::string>& seen)
      : random_(seed, 0, 0),
        config_(RandomConfig()),
        market_(config_),
        reference_(config_),
        seen_(seen) {
    for (const ParticipantId client : kClients) LogOn(client);
  }

  void Step() {
    const TimeNs pause =
        Chance(10) ? Pick(1, 1'000) * kMicrosecond : Pick(0, 20) * kMicrosecond;
    market_.Advance(pause);
    reference_.ReleaseDeferred(market_.now());
    Compare();
    if (testing::Test::HasFatalFailure()) return;

    const std::int64_t choice = Pick(1, 1'000);
    const ParticipantId client = kClients[Index(3)];
    if (choice <= 400) {
      SendQuotes(client);
    } else if (choice <= 750) {
      SendOrder(client);
    } else if (choice <= 800) {
      SendDeleteAll(client);
    } else if (choice <= 830) {
      SendProtection(client);
    } else if (choice <= 860) {
      SendReactivate(client);
    } else if (choice <= 900) {
      MoveFuture();
    } else if (choice <= 940) {
      const std::vector<QuoteEntry> entries = GoodEntries();
      market_.EnterQuotes(kQuoter, entries);
      reference_.OnQuotes(market_.now(), kQuoter, 0, entries);
    } else if (choice <= 985) {
      const NewOrder order = RandomOrder(0);
      market_.EnterOrder(kSniper, order);
      reference_.OnOrder(market_.now(), kSniper, 0, order);
    } else if (choice <= 992) {
      market_.Disconnect(connections_[client]);
      reference_.Disconnect(client);
      Compare();
      LogOn(client);
    } else if (choice <= 998) {
      LogOn(client);  // ends the connection that is open
    } else {
      market_.Restart();
      reference_.Restart();
      Compare();
      for (const ParticipantId participant : kClients) LogOn(participant);
    }
    Compare();
  }

 private:
  std::int64_t Pick(std::int64_t low, std::int64_t high) {
    return low + random_.Index(high - low + 1);
  }
  std::size_t Index(std::int64_t count) {
    return static_cast<std::size_t>(random_.Index(count));
  }
  bool Chance(std::int64_t percent) { return Pick(1, 100) <= percent; }

  ExchangeConfig RandomConfig() {
    ExchangeConfig config = SmallExchange();
    config.option_count = kOptionCount;
    for (const ParticipantId client : kClients) {
      if (Chance(50)) {
        config.participants[client].message_limit =
            static_cast<std::uint32_t>(Pick(1, 20));
      }
    }
    config.throttle_window = Pick(10, 500) * kMicrosecond;
    config.reject_limit = static_cast<std::uint32_t>(Pick(1, 10));
    config.max_quote_entries = static_cast<std::uint16_t>(Pick(1, 3));
    if (Chance(50)) config.deferral = Pick(1, 50) * kMicrosecond;
    config.max_deferred_orders = static_cast<std::size_t>(Pick(1, 4));
    if (Chance(50))
      config.max_resting_orders = static_cast<std::size_t>(Pick(3, 20));
    return config;
  }

  void LogOn(ParticipantId client) {
    connections_[client] = market_.LogOn(client);
    market_.Take(connections_[client]);  // the session tests check these
    reference_.LogOn(client);
  }

  // Requests. Most are good, and some have one of the possible errors.

  std::int32_t OptionPrice() {
    const auto price = static_cast<std::int32_t>(10 * Pick(1, 8));
    return Chance(3) ? price - 5 : price;
  }

  QuoteEntry RandomEntry() {
    const auto qty = [this] {
      if (Chance(2)) return Chance(50) ? -1 : 10'001;
      return Chance(15) ? 0 : static_cast<Qty>(Pick(1, 5));
    };
    const std::int32_t bid = OptionPrice();
    const std::int32_t ask =
        Chance(5) ? OptionPrice()
                  : bid + 10 * static_cast<std::int32_t>(Pick(1, 4));
    QuoteEntry entry = Quote(static_cast<InstrumentId>(Pick(1, kOptionCount)),
                             bid, qty(), ask, qty());
    if (Chance(40)) entry.sides = static_cast<std::uint8_t>(Pick(1, 2));
    return entry;
  }

  // Entries that the exchange must accept from a trader in its process.
  std::vector<QuoteEntry> GoodEntries() {
    std::vector<QuoteEntry> entries;
    for (InstrumentId option = 1; option <= kOptionCount; ++option) {
      entries.push_back(RandomEntry());
      entries.back().instrument = option;
    }
    return entries;
  }

  void SendQuotes(ParticipantId client) {
    std::vector<QuoteEntry> entries;
    const std::int64_t count = Chance(3) ? 0 : Pick(1, 3);
    for (std::int64_t i = 0; i < count; ++i) {
      QuoteEntry entry = RandomEntry();
      if (Chance(1)) entry.instrument = Chance(50) ? 0 : kOptionCount + 1;
      if (Chance(1)) entry.sides = Chance(50) ? 0 : 4;
      entries.push_back(entry);
    }
    const std::uint32_t seq = market_.next_seq(connections_[client]);
    market_.SendQuotes(connections_[client], entries);
    Check(client, reference_.OnQuotes(market_.now(), client, seq, entries));
  }

  NewOrder RandomOrder(ClientOrderId id) {
    const bool future = Chance(25);
    // One draw per statement: compilers may evaluate arguments in any order.
    const auto instrument =
        future ? kFutureId : static_cast<InstrumentId>(Pick(1, kOptionCount));
    const auto price =
        future ? static_cast<std::int32_t>(50 * Pick(12, 28)) : OptionPrice();
    const auto qty = static_cast<Qty>(future ? Pick(1, 250) : Pick(1, 12));
    NewOrder order = Buy(id, instrument, price, qty, Chance(50) ? kDay : kIoc);
    if (Chance(50)) order.side = Side::kAsk;
    if (Chance(1)) order.qty = Chance(50) ? 0 : 10'001;
    if (Chance(1)) order.instrument = kOptionCount + 1;
    if (Chance(1)) order.side = Side{2};
    if (Chance(1)) order.tif = TimeInForce{2};
    return order;
  }

  void SendOrder(ParticipantId client) {
    const NewOrder order =
        RandomOrder(Chance(2) ? next_order_id_ - 1 : next_order_id_++);
    const std::uint32_t seq = market_.next_seq(connections_[client]);
    market_.Send(connections_[client], order);
    Check(client, reference_.OnOrder(market_.now(), client, seq, order));
  }

  Product RandomProduct() {
    return Chance(5) ? Product::kFuture : Product::kOptions;
  }

  void SendDeleteAll(ParticipantId client) {
    const DeleteAllQuotes request{.product = RandomProduct()};
    const std::uint32_t seq = market_.next_seq(connections_[client]);
    market_.Send(connections_[client], request);
    Check(client, reference_.OnDeleteAll(market_.now(), client, seq, request));
  }

  void SendProtection(ParticipantId client) {
    const SetProtection request{.window_ns = static_cast<std::uint64_t>(
                                    Pick(0, 5) * 100 * kMicrosecond),
                                .volume_limit = static_cast<Qty>(Pick(-1, 10)),
                                .product = RandomProduct()};
    const std::uint32_t seq = market_.next_seq(connections_[client]);
    market_.Send(connections_[client], request);
    Check(client,
          reference_.OnSetProtection(market_.now(), client, seq, request));
  }

  void SendReactivate(ParticipantId client) {
    const ReactivateQuotes request{.product = RandomProduct()};
    const std::uint32_t seq = market_.next_seq(connections_[client]);
    market_.Send(connections_[client], request);
    Check(client, reference_.OnReactivate(market_.now(), client, seq, request));
  }

  void MoveFuture() {
    const auto value = static_cast<std::int32_t>(50 * Pick(15, 25) + 25);
    market_.MoveFuture(value);
    reference_.MoveFuture(market_.now(), value);
  }

  // Comparison

  // `connected` is what the reference says after a request.
  void Check(ParticipantId client, bool connected) {
    ASSERT_EQ(market_.IsOpen(connections_[client]), connected);
    if (connected) return;
    Compare();
    LogOn(client);
  }

  void Compare() {
    for (const ParticipantId client : kClients) {
      const std::vector<std::string> messages =
          market_.Take(connections_[client]);
      ASSERT_EQ(messages, reference_.TakeMessages(client)) << client;
      for (const std::string& message : messages) Remember(message);
    }
    for (const Product product : {Product::kFuture, Product::kOptions}) {
      ASSERT_EQ(market_.feed(product).TakeTransactions(),
                reference_.TakeTransactions(product));
      std::vector<std::string> book;
      for (const ReferenceExchange::Resting& order : reference_.Book(product)) {
        book.push_back(std::to_string(order.instrument) +
                       (order.side == Side::kBid ? " bid " : " ask ") +
                       std::to_string(order.price) + "x" +
                       std::to_string(order.qty) + " #" +
                       std::to_string(order.id));
      }
      ASSERT_EQ(market_.Book(product), book);
    }
  }

  void Remember(const std::string& message) {
    const std::string name = message.substr(0, message.find(' '));
    if (name == "Reject" || name == "OrderDone") {
      seen_.insert(name + message.substr(message.rfind(' ')));
    } else if (name == "MassQuoteAck") {
      std::string statuses = message.substr(message.rfind('=') + 1) + ",";
      while (!statuses.empty()) {
        const int status = std::stoi(statuses);
        seen_.insert("bid status " + std::to_string(status % 16));
        seen_.insert("ask status " + std::to_string(status / 16));
        statuses.erase(0, statuses.find(',') + 1);
      }
    } else {
      seen_.insert(name);
    }
  }

  Random random_;
  ExchangeConfig config_;
  TestMarket market_;
  ReferenceExchange reference_;
  std::set<std::string>& seen_;
  std::array<ConnectionId, 4> connections_{};  // by participant
  ClientOrderId next_order_id_ = 1;
};

// A quarter of the seeds in each test, so that they can run at the same time.
void CompareSeeds(std::uint64_t part) {
  std::set<std::string> seen;
  const bool all = ForEachSeed(50, [&](std::uint64_t seed) {
    Driver driver(4 * seed + part, seen);
    for (int i = 0; i < 1'000 && !testing::Test::HasFailure(); ++i)
      driver.Step();
  });
  if (!all) return;
  std::set<std::string> expected = {
      "Ack",           "OrderAck",           "Fill",
      "QuotesDeleted", "OrderDone reason=1", "OrderDone reason=2"};
  for (const int reason : {1, 3, 4, 5, 6, 7, 8, 9, 11})
    expected.insert("Reject reason=" + std::to_string(reason));
  for (int status = 0; status <= 6; ++status) {
    expected.insert("bid status " + std::to_string(status));
    expected.insert("ask status " + std::to_string(status));
  }
  EXPECT_THAT(seen, testing::ContainerEq(expected));
}

TEST(ExchangeVsReference, AgreesAfterEveryRequestA) { CompareSeeds(0); }
TEST(ExchangeVsReference, AgreesAfterEveryRequestB) { CompareSeeds(1); }
TEST(ExchangeVsReference, AgreesAfterEveryRequestC) { CompareSeeds(2); }
TEST(ExchangeVsReference, AgreesAfterEveryRequestD) { CompareSeeds(3); }

}  // namespace
}  // namespace strikeline
