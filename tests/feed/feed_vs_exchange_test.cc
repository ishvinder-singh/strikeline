#include <algorithm>
#include <cstdint>
#include <iterator>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "base/random.h"
#include "base/time.h"
#include "base/types.h"
#include "exchange/exchange_config.h"
#include "feed/feed_handler.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "protocol/feed_messages.h"
#include "protocol/order_messages.h"
#include "protocol/wire.h"
#include "tests/exchange/test_market.h"
#include "tests/feed/feed_tape.h"
#include "tests/seeds.h"

namespace strikeline {
namespace {

constexpr InstrumentId kOptionCount = 60;

ExchangeConfig ManyOptions() {
  ExchangeConfig config = SmallExchange();
  config.option_count = kOptionCount;
  return config;
}

// Sends the feed of random trading through a network that loses, delays and
// repeats packets, and compares the handler's book with the exchange's whenever
// the handler says that it is ready.
class Driver {
 public:
  // `seen` collects what happened.
  Driver(std::uint64_t seed, std::set<std::string>& seen)
      : random_(seed, 0, 0),
        loss_(static_cast<double>(Pick(0, 4)) * 0.1),
        max_delay_(Pick(0, 1) == 0 ? 0 : Pick(1, 400)),
        steps_per_snapshot_(Pick(0, 1) == 0 ? 7 : 500),
        seen_(seen) {}

  // Packets arrive one step after they were sent, or later.
  void Step() {
    ++now_;
    Trade();
    Deliver();
  }

  // Without loss, one snapshot repairs whatever is broken.
  void Finish() {
    loss_ = 0;
    max_delay_ = 0;
    now_ += 1'000;
    Deliver();
    Send(FeedStream::kSnapshot, tape_.Snapshot());
    ++now_;
    Deliver();
    EXPECT_EQ(handler_.state(), FeedState::kInSync);
    EXPECT_EQ(handler_.book().Digest(), tape_.digest());
    EXPECT_EQ(handler_.failed_audits(), 0u);
    EXPECT_EQ(handler_.book_errors(), 0u);
  }

 private:
  struct InFlight {
    TimeNs arrival;
    FeedStream stream;
    Bytes bytes;
  };

  std::int64_t Pick(std::int64_t low, std::int64_t high) {
    return low + random_.Index(high - low + 1);
  }

  void Trade() {
    const std::int64_t choice = Pick(1, 1'000);
    if (choice <= 300) {
      // A refresh of a few options, or of all, which needs several packets.
      const bool all = Pick(1, 10) == 1;
      const auto price = static_cast<std::int32_t>(10 * Pick(5, 10));
      std::vector<QuoteEntry> entries;
      for (InstrumentId option = 1; option <= kOptionCount; ++option) {
        if (all || Pick(1, 20) == 1)
          entries.push_back(Quote(option, price, 5, price + 20, 5));
      }
      if (!entries.empty()) SendOnLines(tape_.EnterQuotes(entries));
    } else if (choice <= 700) {
      const auto option = static_cast<InstrumentId>(Pick(1, kOptionCount));
      const auto price = static_cast<std::int32_t>(10 * Pick(5, 12));
      const auto qty = static_cast<Qty>(Pick(1, 8));
      const TimeInForce tif = Pick(0, 1) == 0 ? kDay : kIoc;
      SendOnLines(tape_.EnterOrder(Buy(0, option, price, qty, tif)));
    } else if (choice <= 998) {
      SendOnLines(tape_.Heartbeat());
    } else {
      tape_.Restart();
    }
    if (Pick(1, steps_per_snapshot_) == 1)
      Send(FeedStream::kSnapshot, tape_.Snapshot());
  }

  void SendOnLines(const std::vector<Bytes>& packets) {
    Send(FeedStream::kLineA, packets);
    Send(FeedStream::kLineB, packets);
  }

  void Send(FeedStream stream, const std::vector<Bytes>& packets) {
    for (const Bytes& packet : packets) {
      while (true) {
        if (random_.Uniform() >= loss_) {
          const bool late = Pick(1, 20) == 1;
          in_flight_.push_back({.arrival = now_ + (late ? max_delay_ : 0),
                                .stream = stream,
                                .bytes = packet});
        }
        if (Pick(1, 50) > 1) break;  // else the same packet again
      }
    }
  }

  void Deliver() {
    std::vector<InFlight> later;
    for (InFlight& packet : std::exchange(in_flight_, {})) {
      if (packet.arrival > now_) {
        later.push_back(std::move(packet));
      } else {
        Receive(packet);
      }
    }
    in_flight_.insert(in_flight_.begin(),
                      std::make_move_iterator(later.begin()),
                      std::make_move_iterator(later.end()));
  }

  void Receive(const InFlight& packet) {
    const FeedState before = handler_.state();
    const std::uint16_t epoch = handler_.epoch();
    const FeedUpdate update = handler_.OnPacket(0, packet.stream, packet.bytes);
    Remember(before, epoch, update, packet.stream);

    const auto header = Load<PacketHeader>(packet.bytes);
    if (header.epoch > epoch) highest_seq_ = 0;
    if (header.kind != PacketKind::kSnapshot &&
        header.epoch == handler_.epoch()) {
      highest_seq_ = std::max(highest_seq_, header.seq);
    }
    if (handler_.state() == FeedState::kInSync) {
      EXPECT_GT(handler_.next_seq(), highest_seq_);
    }
    if (!update.book_ready || handler_.next_seq() == 1) return;
    // The exchange has no digest for a moment within a transaction.
    const auto expected =
        tape_.digests().find({handler_.epoch(), handler_.next_seq() - 1});
    ASSERT_NE(expected, tape_.digests().end());
    ASSERT_EQ(handler_.book().Digest(), expected->second);
  }

  void Remember(FeedState before, std::uint16_t epoch, const FeedUpdate& update,
                FeedStream stream) {
    if (handler_.epoch() != epoch && before == FeedState::kGap)
      seen_.insert("new epoch in a gap");
    if (update.audited_digest) seen_.insert("audit");
    if (update.snapshot_installed && before == FeedState::kInSync)
      seen_.insert("snapshot overtakes a packet");
    if (update.snapshot_installed && handler_.state() == FeedState::kGap)
      seen_.insert("snapshot does not end the gap");
    if (before == FeedState::kGap && handler_.state() == FeedState::kInSync) {
      seen_.insert(stream == FeedStream::kSnapshot ? "gap closed by a snapshot"
                                                   : "gap closed by a line");
    }
    if (handler_.overflows() > 0) seen_.insert("overflow");
  }

  Random random_;
  double loss_;
  TimeNs max_delay_;
  std::int64_t steps_per_snapshot_;
  std::set<std::string>& seen_;
  TimeNs now_ = 0;
  FeedTape tape_{ManyOptions(), Product::kOptions};
  FeedHandler handler_{
      {.channel = Product::kOptions, .option_count = kOptionCount}, 0};
  std::vector<InFlight> in_flight_;
  std::uint64_t highest_seq_ = 0;  // that has arrived, in the handler's epoch
};

TEST(FeedVsExchange, BookAgreesWheneverItIsReady) {
  std::set<std::string> seen;
  const bool all = ForEachSeed(200, [&](std::uint64_t seed) {
    Driver driver(seed, seen);
    for (int i = 0; i < 1'000 && !testing::Test::HasFailure(); ++i)
      driver.Step();
    if (!testing::Test::HasFailure()) driver.Finish();
  });
  if (!all) return;
  EXPECT_THAT(seen, testing::UnorderedElementsAre(
                        "audit", "gap closed by a line",
                        "gap closed by a snapshot", "new epoch in a gap",
                        "overflow", "snapshot does not end the gap",
                        "snapshot overtakes a packet"));
}

}  // namespace
}  // namespace strikeline
