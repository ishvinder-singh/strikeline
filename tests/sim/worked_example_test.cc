#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "apps/scenario.h"
#include "base/time.h"
#include "base/types.h"
#include "journal/journal.h"
#include "journal/records.h"
#include "maker/hot_path.h"
#include "pricing/vol_surface.h"
#include "protocol/feed_messages.h"
#include "protocol/order_messages.h"
#include "protocol/wire.h"
#include "sim/invariants.h"
#include "sim/maker_client.h"
#include "sim/sim_client.h"
#include "sim/sim_config.h"
#include "sim/simulator.h"
#include "tests/reference/reference_oracle.h"
#include "world/world_config.h"

namespace strikeline {
namespace {

using testing::ElementsAreArray;

// Hands everything to a market maker and keeps the bytes.
class TapedMaker final : public SimClient {
 public:
  explicit TapedMaker(const SimConfig& config) : maker_(config) {}

  void OnFeedPacket(TimeNs now, Product channel, FeedStream stream,
                    std::span<const std::byte> packet,
                    ClientSink& sink) override {
    if (channel == Product::kFuture && stream == FeedStream::kLineA &&
        Load<PacketHeader>(packet).kind == PacketKind::kIncremental) {
      packets.emplace_back(packet.begin(), packet.end());
    }
    Tape tape(*this, sink);
    maker_.OnFeedPacket(now, channel, stream, packet, tape);
  }
  void OnTimer(TimeNs now, ClientSink& sink) override {
    Tape tape(*this, sink);
    maker_.OnTimer(now, tape);
  }
  [[nodiscard]] TimeNs NextTimer() const override { return maker_.NextTimer(); }
  void OnSurface(TimeNs now, const VolSurface& surface,
                 ClientSink& sink) override {
    maker_.OnSurface(now, surface, sink);
  }
  void OnRestart(TimeNs now) override { maker_.OnRestart(now); }
  [[nodiscard]] bool wants_connection() const override { return true; }
  void OnConnected(TimeNs now, ClientSink& sink) override {
    maker_.OnConnected(now, sink);
  }
  void OnOrderBytes(TimeNs now, std::span<const std::byte> bytes,
                    ClientSink& sink) override {
    received.emplace_back(bytes.begin(), bytes.end());
    Tape tape(*this, sink);
    maker_.OnOrderBytes(now, bytes, tape);
  }
  [[nodiscard]] std::optional<Belief> BeliefAbout(
      Product channel) const override {
    return maker_.BeliefAbout(channel);
  }
  [[nodiscard]] const HotPath* maker() const override { return maker_.maker(); }

  std::vector<std::vector<std::byte>> packets;  // of the future, from line A
  std::vector<std::vector<std::byte>> sent;     // without the logon
  std::vector<std::vector<std::byte>> received;

 private:
  class Tape final : public ClientSink {
   public:
    Tape(TapedMaker& owner, ClientSink& sink) : owner_(owner), sink_(sink) {}
    void Send(std::span<const std::byte> message) override {
      owner_.sent.emplace_back(message.begin(), message.end());
      sink_.Send(message);
    }
    void CloseConnection() override { sink_.CloseConnection(); }
    void Journal(const Record& record) override { sink_.Journal(record); }

   private:
    TapedMaker& owner_;
    ClientSink& sink_;
  };

  MakerClient maker_;
};

std::string Hex(const std::vector<std::byte>& bytes) {
  std::string text;
  for (std::size_t i = 0; i < bytes.size(); ++i) {
    if (i > 0 && i % 8 == 0) text += " ";
    std::array<char, 3> digits{};
    std::snprintf(digits.data(), digits.size(), "%02x",
                  std::to_integer<unsigned>(bytes[i]));
    text += digits.data();
  }
  return text;
}

std::string Milliseconds(TimeNs time) {
  std::array<char, 32> text{};
  std::snprintf(text.data(), text.size(), "%.4f ",
                static_cast<double>(time) / kMillisecond);
  return text.data();
}

const char* NameOf(Side side) { return side == Side::kBid ? "bid" : "ask"; }

// The journal as a list of what matters. Consecutive changes of quotes at the
// same time share a line.
std::vector<std::string> Timeline(std::span<const std::byte> journal) {
  std::vector<std::string> lines;
  const auto reader = JournalReader::Open(journal);
  if (!reader) return lines;
  TimeNs last_quote = -1;
  for (std::size_t i = 0; i < reader->size(); ++i) {
    const Record record = (*reader)[i];
    std::string line;
    switch (record.type) {
      case RecordType::kFutureMove: {
        const auto move = BodyOf<FutureMove>(record);
        line = "future at " + std::to_string(move.new_value.units()) +
               ", packet " + std::to_string(move.packet);
        break;
      }
      case RecordType::kConnectionChange:
        line = "exchange: logon";
        break;
      case RecordType::kQuoteChange: {
        const auto quote = BodyOf<QuoteChange>(record);
        line = " " + std::to_string(quote.instrument) + " " +
               NameOf(quote.side) + " " + std::to_string(quote.price.units()) +
               " x" + std::to_string(quote.open_qty) + " #" +
               std::to_string(quote.order_id);
        if (last_quote == record.time) {
          lines.back() += line;
          continue;
        }
        last_quote = record.time;
        line = "exchange:" + line;
        break;
      }
      case RecordType::kMatch: {
        const auto match = BodyOf<MatchMade>(record);
        line = "exchange: participant " +
               std::to_string(match.incoming_participant) + " trades " +
               std::to_string(match.qty) + " of " +
               std::to_string(match.instrument) + " at " +
               std::to_string(match.price.units()) + ", trade " +
               std::to_string(match.trade_id);
        break;
      }
      case RecordType::kRequest: {
        const auto request = BodyOf<RequestHandled>(record);
        if (request.message_type !=
            static_cast<std::uint8_t>(MessageType::kDeleteAllQuotes)) {
          continue;
        }
        line = "exchange: Delete All";
        break;
      }
      case RecordType::kRequestSent: {
        const auto request = BodyOf<RequestSent>(record);
        if (request.message_type !=
            static_cast<std::uint8_t>(MessageType::kDeleteAllQuotes)) {
          continue;
        }
        line = "maker: Delete All, " + std::to_string(request.available) +
               " messages left";
        break;
      }
      case RecordType::kResponseReceived: {
        const auto response = BodyOf<ResponseReceived>(record);
        if (response.message_type !=
            static_cast<std::uint8_t>(MessageType::kFill)) {
          continue;
        }
        line = "maker: fill of " + std::to_string(response.instrument) +
               ", position " + std::to_string(response.position);
        break;
      }
      case RecordType::kGapOpened:
        if (record.actor != Actor::kHotPath) continue;
        line = "maker: gap, next is packet " +
               std::to_string(BodyOf<GapOpened>(record).next_seq);
        break;
      case RecordType::kGapClosed:
        if (record.actor != Actor::kHotPath) continue;
        line = "maker: no gap, next is packet " +
               std::to_string(BodyOf<GapClosed>(record).next_seq);
        break;
      default:
        continue;
    }
    lines.push_back(Milliseconds(record.time) + line);
  }
  return lines;
}

// The end-to-end example of scenarios/w1.ini. All numbers were calculated by a
// second program, which knows only the description of the rules.
TEST(Sim, WorkedExample) {
  SimInput input = ReadScenario(
      SL_SOURCE_DIR "/scenarios/w1.ini",
      {"world.moves_file=" SL_SOURCE_DIR "/scenarios/w1_moves.csv",
       "world.trades_file=" SL_SOURCE_DIR "/scenarios/w1_trades.csv",
       "sim.faults_file=" SL_SOURCE_DIR "/scenarios/w1_faults.csv"});
  TapedMaker client(input.config);
  ReferenceOracle oracle(MakeExchangeConfig(input.config.world));
  Simulator simulator(input, client, &oracle);
  simulator.Run();
  EXPECT_EQ(simulator.violation().value_or(Violation{}).what, "");

  // The exchange handles a message 10.5 us after it has left the maker. The
  // maker decides at the time shown, and its first message leaves 2 us later,
  // or 7 us if it had to price the options.
  const std::vector<std::string> expected = {
      "0.0000 future at 500025, packet 1",
      "0.0125 exchange: logon",
      "0.0350 exchange: 1 bid 12880 x10 #3 1 ask 13010 x10 #4"
      " 2 bid 7860 x10 #5 2 ask 7990 x10 #6",
      "0.0360 exchange: 3 bid 10240 x10 #7 3 ask 10370 x10 #8"
      " 4 bid 10220 x10 #9 4 ask 10350 x10 #10",
      "0.0370 exchange: 5 bid 7980 x10 #11 5 ask 8110 x10 #12"
      " 6 bid 12960 x10 #13 6 ask 13090 x10 #14",
      "50.3000 future at 499025, packet 2",
      "50.3100 maker: Delete All, 1 messages left",
      "50.3205 exchange: participant 2 trades 1 of 3 at 10240, trade 1",
      "50.3205 exchange: 3 bid 10240 x9 #7",
      "50.3275 exchange: Delete All",
      "50.3305 maker: fill of 3, position 1",
      "102.0350 exchange: 1 bid 12300 x10 #18 1 ask 12430 x10 #19"
      " 2 bid 8280 x10 #20 2 ask 8410 x10 #21",
      "102.0360 exchange: 3 bid 9740 x10 #22 3 ask 9870 x10 #23"
      " 4 bid 10710 x10 #24 4 ask 10840 x10 #25",
      "102.0370 exchange: 5 bid 7550 x10 #26 5 ask 7680 x10 #27"
      " 6 bid 13530 x10 #28 6 ask 13660 x10 #29",
      "207.2000 future at 498525, packet 3",
      "207.2405 exchange: participant 3 trades 10 of 6 at 13660, trade 2",
      "207.2405 exchange: 6 ask 0 x0 #0",
      "207.2410 exchange: participant 3 trades 10 of 1 at 12300, trade 3",
      "207.2410 exchange: 1 bid 0 x0 #0",
      "207.2505 maker: fill of 6, position -10",
      "207.2525 maker: fill of 1, position 10",
      "207.2630 exchange: 6 ask 13660 x10 #34",
      "207.2650 exchange: 1 bid 12300 x10 #35",
      "208.2100 maker: gap, next is packet 3",
      "208.4100 maker: Delete All, 2 messages left",
      "208.4225 exchange: Delete All",
      "210.0100 maker: no gap, next is packet 4",
      "309.2650 exchange: 1 bid 12020 x10 #36 1 ask 12150 x10 #37"
      " 2 bid 8490 x10 #38 2 ask 8620 x10 #39",
      "309.2660 exchange: 3 bid 9490 x10 #40 3 ask 9620 x10 #41"
      " 4 bid 10970 x10 #42 4 ask 11100 x10 #43",
      "309.2670 exchange: 5 bid 7350 x10 #44 5 ask 7480 x10 #45"
      " 6 bid 13820 x10 #46 6 ask 13950 x10 #47",
  };
  EXPECT_THAT(Timeline(simulator.journal()), ElementsAreArray(expected));

  const HotPath& maker = *client.maker();
  const std::array positions = {10, 0, 1, 0, 0, -10};
  for (std::size_t i = 0; i < positions.size(); ++i) {
    EXPECT_EQ(maker.orders().position(static_cast<InstrumentId>(i + 1)),
              positions.at(i));
  }
  EXPECT_EQ(maker.orders().position(kFutureId), 0);
  EXPECT_NEAR(maker.exposure().delta, 12.02, 0.005);
  EXPECT_EQ(simulator.world().exchange().book(Product::kFuture).Digest(),
            0x37574ac0a3915785u);
  EXPECT_EQ(simulator.world().exchange().book(Product::kOptions).Digest(),
            0x00b3f85e5a1b6557u);

  // Bytes
  ASSERT_GE(client.sent.size(), 4u);
  EXPECT_EQ(Hex(client.sent[0]),
            "4000030002000000 e457000000000000 0202000000000000 "
            "0100030050320000 0a000000d2320000 0a00000002000300 "
            "b41e00000a000000 361f00000a000000");
  EXPECT_EQ(Hex(client.sent[3]),
            "1800040005000000 70abff0200000000 0200000000000000");
  ASSERT_GE(client.packets.size(), 2u);
  EXPECT_EQ(Hex(client.packets[1]),
            "0200000000000000 6084ff0200000000 0100680001000401 "
            "1000020000000000 0100000000000000 1000020100000000 "
            "0200000000000000 1800010000000000 0f00000000000000 "
            "389d070064000000 1800010100000000 1000000000000000 "
            "6a9d070064000000");
  const auto fill = std::ranges::find_if(client.received, [](const auto& b) {
    return Load<MessageHeader>(b).type == MessageType::kFill;
  });
  ASSERT_NE(fill, client.received.end());
  EXPECT_EQ(Hex(*fill),
            "3800480005000000 74d4ff0200000000 0700000000000000 "
            "0000000000000000 0100000000000000 0028000001000000 "
            "0900000003000001");
}

}  // namespace
}  // namespace strikeline
