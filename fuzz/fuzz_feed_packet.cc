#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>

#include "base/check.h"
#include "base/types.h"
#include "book/order_book.h"
#include "protocol/feed_decoder.h"
#include "protocol/feed_messages.h"
#include "protocol/wire.h"

namespace strikeline {
namespace {

struct Applier {
  OrderBook& book;

  void operator()(const OrderAdd& m) const {
    static_cast<void>(book.Add({.id = m.order_id,
                                .instrument = m.instrument,
                                .side = m.side,
                                .price = m.price,
                                .qty = m.qty}));
  }
  void operator()(const OrderDelete& m) const {
    static_cast<void>(book.Delete(m.order_id));
  }
  void operator()(const OrderReduce& m) const {
    static_cast<void>(book.Reduce(m.order_id, m.new_qty));
  }
  void operator()(const OrderExecute& m) const {
    static_cast<void>(book.Execute(m.order_id, m.qty));
  }
  void operator()(const SnapshotBegin& /*m*/) const { book.Clear(); }
  void operator()(const SnapshotEnd& /*m*/) const {}
};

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

}  // namespace
}  // namespace strikeline

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data,
                                      std::size_t size);

// Any bytes are refused or applied to a book without undefined behaviour. The
// input is a list of packets, each after its size in two bytes.
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data,
                                      std::size_t size) {
  using namespace strikeline;  // NOLINT(google-build-using-namespace)
  OrderBook future(kFutureId, 1, 16);
  OrderBook options(1, 4, 16);
  auto rest = std::as_bytes(std::span(data, size));
  while (rest.size() >= sizeof(std::uint16_t)) {
    const std::size_t wanted = Load<std::uint16_t>(rest);
    rest = rest.subspan(sizeof(std::uint16_t));
    const auto packet = rest.first(std::min(wanted, rest.size()));
    rest = rest.subspan(packet.size());
    if (CheckPacket(packet) != PacketError::kNone) continue;
    const auto header = Load<PacketHeader>(packet);
    ForEachMessage(
        packet, Applier{header.channel == Product::kFuture ? future : options});
  }
  CheckConsistent(future);
  CheckConsistent(options);
  return 0;
}
