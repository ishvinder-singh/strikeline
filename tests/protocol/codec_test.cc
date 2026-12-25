#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string>
#include <vector>

#include "base/random.h"
#include "base/types.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "protocol/feed_decoder.h"
#include "protocol/feed_messages.h"
#include "protocol/order_messages.h"
#include "protocol/stream_decoder.h"
#include "protocol/wire.h"
#include "tests/protocol/describe.h"
#include "tests/protocol/hex.h"
#include "tests/protocol/packet_builder.h"
#include "tests/seeds.h"

namespace strikeline {
namespace {

using ::testing::ElementsAre;
using ::testing::ElementsAreArray;

// The expected bytes come from a separate model in Python.
TEST(Codec, MatchesGoldenBytes) {
  std::vector<std::byte> quote;
  AppendBytes(quote, MassQuote{.header = HeaderFor<MassQuote>(2, 22'500, 64),
                               .entry_count = 2});
  AppendBytes(quote, QuoteEntry{.instrument = 1,
                                .sides = 3,
                                .bid_price = Price(12'880),
                                .bid_qty = 10,
                                .ask_price = Price(13'010),
                                .ask_qty = 10});
  AppendBytes(quote, QuoteEntry{.instrument = 2,
                                .sides = 3,
                                .bid_price = Price(7'860),
                                .bid_qty = 10,
                                .ask_price = Price(7'990),
                                .ask_qty = 10});
  EXPECT_EQ(Hex(quote),
            "4000030002000000 e457000000000000 0202000000000000 "
            "0100030050320000 0a000000d2320000 0a00000002000300 "
            "b41e00000a000000 361f00000a000000");

  const DeleteAllQuotes delete_all{
      .header = HeaderFor<DeleteAllQuotes>(5, 50'310'000)};
  EXPECT_EQ(Hex(AsBytes(delete_all)),
            "1800040005000000 70abff0200000000 0200000000000000");

  const Fill fill{.header = HeaderFor<Fill>(5, 50'320'500),
                  .order_id = 7,
                  .trade_id = 1,
                  .price = Price(10'240),
                  .qty = 1,
                  .leaves_qty = 9,
                  .instrument = 3,
                  .is_quote = 1};
  EXPECT_EQ(Hex(AsBytes(fill)),
            "3800480005000000 74d4ff0200000000 0700000000000000 "
            "0000000000000000 0100000000000000 0028000001000000 "
            "0900000003000001");

  const auto packet = MakePacket(
      {.seq = 2, .send_time_ns = 50'300'000, .epoch = 1, .flags = kLastPacket},
      OrderDelete{.side = Side::kBid, .order_id = 1},
      OrderDelete{.side = Side::kAsk, .order_id = 2},
      OrderAdd{.side = Side::kBid,
               .order_id = 15,
               .price = Price(499'000),
               .qty = 100},
      OrderAdd{.side = Side::kAsk,
               .order_id = 16,
               .price = Price(499'050),
               .qty = 100});
  EXPECT_EQ(Hex(packet),
            "0200000000000000 6084ff0200000000 0100680001000401 "
            "1000020000000000 0100000000000000 1000020100000000 "
            "0200000000000000 1800010000000000 0f00000000000000 "
            "389d070064000000 1800010100000000 1000000000000000 "
            "6a9d070064000000");
}

TEST(Codec, DecodesEveryFeedMessage) {
  const auto incremental =
      MakePacket({},
                 OrderAdd{.side = Side::kAsk,
                          .instrument = 3,
                          .order_id = 9,
                          .price = Price(120),
                          .qty = 5},
                 OrderDelete{.instrument = 4, .order_id = 8},
                 OrderReduce{.instrument = 5, .order_id = 7, .new_qty = 2},
                 OrderExecute{.instrument = 6,
                              .order_id = 6,
                              .trade_id = 11,
                              .price = Price(130),
                              .qty = 1});
  ASSERT_EQ(CheckPacket(incremental), PacketError::kNone);
  EXPECT_THAT(
      DescribePacket(incremental),
      ElementsAre(
          "OrderAdd side=1 instrument=3 order_id=9 price=120 qty=5",
          "OrderDelete side=0 instrument=4 order_id=8",
          "OrderReduce side=0 instrument=5 order_id=7 new_qty=2",
          "OrderExecute side=0 instrument=6 order_id=6 trade_id=11 price=130 "
          "qty=1"));

  const auto snapshot =
      MakePacket({.channel = Product::kOptions, .kind = PacketKind::kSnapshot},
                 SnapshotBegin{.order_count = 0, .last_seq = 5, .cycle = 2},
                 SnapshotEnd{.order_count = 0, .cycle = 2, .book_digest = 77});
  ASSERT_EQ(CheckPacket(snapshot), PacketError::kNone);
  EXPECT_THAT(DescribePacket(snapshot),
              ElementsAre("SnapshotBegin order_count=0 last_seq=5 cycle=2",
                          "SnapshotEnd order_count=0 cycle=2 book_digest=77"));
}

TEST(Codec, ReservedFieldsAreZero) {
  // Sent as 0. scripts/decode_protocol.py checks this for all messages of the
  // exchange.
  EXPECT_EQ(Hex(AsBytes(QuoteEntry{})),
            "0000000000000000 0000000000000000 00000000");
  // Ignored on arrival.
  const auto packet = MakePacket(
      {}, OrderAdd{.zero = 0xffff, .order_id = 1, .qty = 1},
      OrderReduce{.zero = 7, .order_id = 1, .new_qty = 1, .zero2 = 9});
  EXPECT_EQ(CheckPacket(packet), PacketError::kNone);
}

TEST(Codec, RejectsMalformedPackets) {
  const OrderAdd add{.order_id = 1, .price = Price(10), .qty = 1};
  const auto good = MakePacket({}, add, add);
  ASSERT_EQ(CheckPacket(good), PacketError::kNone);

  // Cut anywhere, it no longer has the length that its header names.
  for (std::size_t size = 0; size < good.size(); ++size) {
    EXPECT_EQ(CheckPacket(std::span(good).first(size)),
              size < sizeof(PacketHeader) ? PacketError::kShorterThanHeader
                                          : PacketError::kWrongLength);
  }

  // Offsets of the fields to change, in the header and in the first message.
  const auto with_byte = [&good](std::size_t offset, int value) {
    auto packet = good;
    packet[offset] = static_cast<std::byte>(value);
    return CheckPacket(packet);
  };
  EXPECT_EQ(with_byte(20, 0), PacketError::kBadHeader);    // channel
  EXPECT_EQ(with_byte(20, 3), PacketError::kBadHeader);    // channel
  EXPECT_EQ(with_byte(21, 3), PacketError::kBadHeader);    // kind
  EXPECT_EQ(with_byte(22, 1), PacketError::kDoesNotFill);  // msg_count
  EXPECT_EQ(with_byte(22, 3), PacketError::kDoesNotFill);  // msg_count
  EXPECT_EQ(with_byte(24, 16), PacketError::kBadMessage);  // size
  EXPECT_EQ(with_byte(24, 0), PacketError::kBadMessage);   // size
  EXPECT_EQ(with_byte(26, 0), PacketError::kBadMessage);   // type
  EXPECT_EQ(with_byte(26, 7), PacketError::kBadMessage);   // type
  EXPECT_EQ(with_byte(27, 2), PacketError::kBadMessage);   // side
  EXPECT_EQ(with_byte(21, 2), PacketError::kBadMessage);   // a heartbeat

  // The last message is cut, although the packet has the right length.
  auto cut = good;
  cut.resize(cut.size() - 4);
  const auto length = static_cast<std::uint16_t>(cut.size());
  std::memcpy(cut.data() + offsetof(PacketHeader, length), &length,
              sizeof(length));
  EXPECT_EQ(CheckPacket(cut), PacketError::kDoesNotFill);

  // Good messages, but more of them than a packet may hold.
  std::vector<std::byte> large;
  for (int count = 0; large.size() <= kMaxPacketBytes; ++count) {
    large = MakePacket({});
    for (int i = 0; i < count; ++i) AppendBytes(large, add);
    const PacketHeader header{
        .length = static_cast<std::uint16_t>(large.size()),
        .msg_count = static_cast<std::uint8_t>(count)};
    std::memcpy(large.data(), &header, sizeof(header));
    EXPECT_EQ(CheckPacket(large), large.size() <= kMaxPacketBytes
                                      ? PacketError::kNone
                                      : PacketError::kWrongLength);
  }

  // A type that does not belong to the kind of the packet.
  EXPECT_EQ(CheckPacket(MakePacket({}, SnapshotBegin{})),
            PacketError::kBadMessage);
  EXPECT_EQ(
      CheckPacket(MakePacket({.kind = PacketKind::kSnapshot}, OrderDelete{})),
      PacketError::kBadMessage);
}

std::vector<std::byte> MakeMassQuote(std::uint32_t seq, std::size_t entries) {
  std::vector<std::byte> bytes;
  AppendBytes(
      bytes,
      MassQuote{.header = HeaderFor<MassQuote>(
                    seq, 0, sizeof(MassQuote) + entries * sizeof(QuoteEntry)),
                .entry_count = static_cast<std::uint8_t>(entries)});
  for (std::size_t i = 0; i < entries; ++i) {
    AppendBytes(bytes, QuoteEntry{.instrument = static_cast<InstrumentId>(i),
                                  .sides = 1,
                                  .bid_price = Price(10),
                                  .bid_qty = 1});
  }
  return bytes;
}

TEST(Codec, AnySplitGivesTheSameMessages) {
  ForEachSeed(200, [](std::uint64_t seed) {
    Random random(seed, 0, 0);
    std::vector<std::byte> stream;
    std::vector<std::string> sent;
    for (std::uint32_t seq = 1; seq <= 50; ++seq) {
      std::vector<std::byte> message;
      switch (random.Index(3)) {
        case 0:
          AppendBytes(message,
                      Heartbeat{.header = HeaderFor<Heartbeat>(seq, 0)});
          break;
        case 1:
          AppendBytes(message, NewOrder{.header = HeaderFor<NewOrder>(seq, 0),
                                        .client_order_id = random.Next()});
          break;
        default:
          message = MakeMassQuote(seq, static_cast<std::size_t>(
                                           random.Index(kMaxQuoteEntries + 1)));
          break;
      }
      sent.push_back(DescribeMessage(message, HeaderText::kInclude));
      stream.insert(stream.end(), message.begin(), message.end());
    }

    StreamDecoder decoder(Sender::kClient);
    std::vector<std::string> received;
    std::span<const std::byte> rest(stream);
    while (!rest.empty()) {
      const std::size_t size = std::min(
          rest.size(), static_cast<std::size_t>(
                           random.Index(random.Index(2) == 0 ? 20 : 3'000)));
      EXPECT_TRUE(decoder.Feed(
          rest.first(size), [&received](std::span<const std::byte> message) {
            EXPECT_TRUE(LengthFitsType(message));
            received.push_back(DescribeMessage(message, HeaderText::kInclude));
            return true;
          }));
      rest = rest.subspan(size);
    }
    EXPECT_THAT(received, ElementsAreArray(sent));
  });
}

TEST(Codec, FramingErrorEndsTheStream) {
  const auto accepts = [](Sender sender, std::uint16_t length,
                          MessageType type) {
    StreamDecoder decoder(sender);
    const MessageHeader header{.length = length, .type = type};
    return decoder.Feed(AsBytes(header),
                        [](std::span<const std::byte>) { return true; });
  };
  EXPECT_TRUE(accepts(Sender::kClient, 16, MessageType::kHeartbeat));
  EXPECT_TRUE(accepts(Sender::kClient, 1304, MessageType::kMassQuote));
  EXPECT_FALSE(accepts(Sender::kClient, 15, MessageType::kHeartbeat));
  EXPECT_FALSE(accepts(Sender::kClient, 1305, MessageType::kMassQuote));
  EXPECT_FALSE(accepts(Sender::kClient, 16, MessageType{0}));
  EXPECT_FALSE(accepts(Sender::kClient, 16, MessageType{8}));
  EXPECT_FALSE(accepts(Sender::kClient, 24, MessageType::kAck));
  EXPECT_TRUE(accepts(Sender::kExchange, 24, MessageType::kAck));
  EXPECT_FALSE(accepts(Sender::kExchange, 24, MessageType{74}));
  EXPECT_FALSE(accepts(Sender::kExchange, 16, MessageType::kHeartbeat));
}

TEST(Codec, StopsWhenTheReceiverAsksForIt) {
  std::vector<std::byte> stream;
  for (std::uint32_t seq = 1; seq <= 3; ++seq)
    AppendBytes(stream, Heartbeat{.header = HeaderFor<Heartbeat>(seq, 0)});
  StreamDecoder decoder(Sender::kClient);
  int messages = 0;
  const auto count = [&messages](std::span<const std::byte>) {
    return ++messages < 2;
  };
  EXPECT_FALSE(decoder.Feed(stream, count));
  EXPECT_EQ(messages, 2);
  // The rest of the stream is lost, so what follows would make no sense.
  messages = 0;
  EXPECT_FALSE(decoder.Feed(stream, count));
  EXPECT_EQ(messages, 0);
  decoder.Reset();
  EXPECT_FALSE(decoder.Feed(stream, count));
  EXPECT_EQ(messages, 2);
}

TEST(Codec, ChecksTheLengthOfEveryType) {
  const auto fits = [](MessageType type, std::size_t length,
                       std::uint8_t count = 0) {
    std::vector<std::byte> message(length);
    const MessageHeader header{.length = static_cast<std::uint16_t>(length),
                               .type = type};
    std::memcpy(message.data(), &header, sizeof(header));
    if (type == MessageType::kMassQuote && length > 17)
      message[17] = std::byte{count};
    if (type == MessageType::kMassQuoteAck && length > 28)
      message[28] = std::byte{count};
    return LengthFitsType(message);
  };
  struct Size {
    MessageType type;
    std::size_t length;
  };
  const std::vector<Size> sizes = {{MessageType::kLogon, 32},
                                   {MessageType::kHeartbeat, 16},
                                   {MessageType::kMassQuote, 24},
                                   {MessageType::kDeleteAllQuotes, 24},
                                   {MessageType::kNewOrder, 40},
                                   {MessageType::kSetProtection, 32},
                                   {MessageType::kReactivateQuotes, 24},
                                   {MessageType::kLogonAck, 48},
                                   {MessageType::kServerHeartbeat, 16},
                                   {MessageType::kAck, 24},
                                   {MessageType::kMassQuoteAck, 32},
                                   {MessageType::kReject, 24},
                                   {MessageType::kOrderAck, 40},
                                   {MessageType::kOrderDone, 32},
                                   {MessageType::kFill, 56},
                                   {MessageType::kQuotesDeleted, 24}};
  for (const auto& [type, length] : sizes) {
    EXPECT_TRUE(fits(type, length)) << static_cast<int>(type);
    EXPECT_FALSE(fits(type, length + 1)) << static_cast<int>(type);
    if (length > sizeof(MessageHeader)) {
      EXPECT_FALSE(fits(type, length - 1)) << static_cast<int>(type);
    }
  }
  EXPECT_TRUE(fits(MessageType::kMassQuote, 24 + 3 * 20, 3));
  EXPECT_FALSE(fits(MessageType::kMassQuote, 24 + 3 * 20, 4));
  EXPECT_TRUE(fits(MessageType::kMassQuoteAck, 40, 1));
  EXPECT_TRUE(fits(MessageType::kMassQuoteAck, 40, 8));
  EXPECT_FALSE(fits(MessageType::kMassQuoteAck, 40, 9));
}

}  // namespace
}  // namespace strikeline
