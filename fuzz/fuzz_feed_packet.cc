#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <vector>

#include "base/check.h"
#include "base/types.h"
#include "book/order_book.h"
#include "feed/feed_handler.h"
#include "protocol/feed_messages.h"
#include "protocol/wire.h"

namespace strikeline {
namespace {

// The links and totals must describe the same orders that the index finds.
void CheckConsistent(const OrderBook& book) {
  std::size_t count = 0;
  book.ForEachOrder([&](const Order& order) {
    const OrderBook::Slot slot = book.Find(order.id);
    SL_CHECK(slot != OrderBook::kNoSlot && book.order(slot) == order);
    SL_CHECK(order.qty > 0);
    ++count;
  });
  SL_CHECK(count == book.order_count());
}

// How a packet is delivered. Random bytes would hardly ever have the number
// that a handler waits for.
struct Control {
  explicit Control(std::byte byte)
      : stream(static_cast<FeedStream>(
            std::min(std::to_integer<int>(byte) % 4, 2))),
        numbering(std::to_integer<unsigned>(byte) / 4 % 4) {}

  FeedStream stream;
  // 0: keep the header. 1, 2, 3: this many places after the last packet, with
  // the right epoch and length.
  std::uint64_t numbering;
};

}  // namespace
}  // namespace strikeline

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data,
                                      std::size_t size);

// Any bytes are refused or applied to a book without undefined behaviour. The
// input is a list of packets, each after a control byte and its size in two
// bytes.
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data,
                                      std::size_t size) {
  using namespace strikeline;  // NOLINT(google-build-using-namespace)
  std::array handlers = {
      FeedHandler({.channel = Product::kFuture, .max_resting_orders = 16}, 0),
      FeedHandler({.channel = Product::kOptions,
                   .option_count = 4,
                   .max_resting_orders = 16},
                  0)};
  auto rest = std::as_bytes(std::span(data, size));
  while (rest.size() >= 1 + sizeof(std::uint16_t)) {
    const Control control(rest[0]);
    const std::size_t wanted = Load<std::uint16_t>(rest.subspan(1));
    rest = rest.subspan(1 + sizeof(std::uint16_t));
    const auto bytes = rest.first(std::min(wanted, rest.size()));
    rest = rest.subspan(bytes.size());
    for (FeedHandler& handler : handlers) {
      // Of exactly this size, so that a read past the end is an error.
      std::vector<std::byte> packet(bytes.begin(), bytes.end());
      if (control.numbering > 0 && packet.size() >= sizeof(PacketHeader)) {
        auto header = Load<PacketHeader>(packet);
        header.seq = handler.next_seq() + control.numbering - 1;
        header.epoch = std::max<std::uint16_t>(handler.epoch(), 1);
        header.length = static_cast<std::uint16_t>(packet.size());
        std::memcpy(packet.data(), &header, sizeof(header));
      }
      static_cast<void>(handler.OnPacket(0, control.stream, packet));
    }
  }
  for (const FeedHandler& handler : handlers) CheckConsistent(handler.book());
  return 0;
}
