#include "tests/reference/reference_oracle.h"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string>
#include <vector>

#include "base/time.h"
#include "base/types.h"
#include "book/order_book.h"
#include "exchange/exchange.h"
#include "exchange/exchange_config.h"
#include "protocol/order_messages.h"
#include "protocol/wire.h"
#include "tests/reference/reference_exchange.h"
#include "world/world_config.h"

namespace strikeline {
namespace {

std::string DescribeOrder(OrderId id, InstrumentId instrument,
                          std::int32_t price, Qty qty) {
  return "order " + std::to_string(id) + " (" + std::to_string(qty) +
         " of instrument " + std::to_string(instrument) + " at " +
         std::to_string(price) + ")";
}

}  // namespace

void ReferenceOracle::OnFutureMove(TimeNs now, Price value) {
  exchange_.MoveFuture(now, value.units());
}

void ReferenceOracle::OnQuotes(TimeNs now, ParticipantId participant,
                               std::span<const QuoteEntry> entries) {
  exchange_.OnQuotes(now, participant, 0, {entries.begin(), entries.end()});
}

void ReferenceOracle::OnOrder(TimeNs now, ParticipantId participant,
                              const NewOrder& order) {
  exchange_.OnOrder(now, participant, 0, order);
}

void ReferenceOracle::OnMessage(TimeNs now, ParticipantId participant,
                                std::span<const std::byte> message) {
  const auto header = Load<MessageHeader>(message);
  switch (header.type) {
    case MessageType::kLogon:
      exchange_.LogOn(participant);
      break;
    case MessageType::kMassQuote: {
      std::vector<QuoteEntry> entries(Load<MassQuote>(message).entry_count);
      std::memcpy(entries.data(), message.data() + sizeof(MassQuote),
                  entries.size() * sizeof(QuoteEntry));
      exchange_.OnQuotes(now, participant, header.seq, entries);
      break;
    }
    case MessageType::kDeleteAllQuotes:
      exchange_.OnDeleteAll(now, participant, header.seq,
                            Load<DeleteAllQuotes>(message));
      break;
    case MessageType::kNewOrder:
      exchange_.OnOrder(now, participant, header.seq, Load<NewOrder>(message));
      break;
    case MessageType::kSetProtection:
      exchange_.OnSetProtection(now, participant, header.seq,
                                Load<SetProtection>(message));
      break;
    case MessageType::kReactivateQuotes:
      exchange_.OnReactivate(now, participant, header.seq,
                             Load<ReactivateQuotes>(message));
      break;
    default:  // a heartbeat
      break;
  }
}

void ReferenceOracle::OnDisconnected(TimeNs /*now*/,
                                     ParticipantId participant) {
  exchange_.Disconnect(participant);
}

void ReferenceOracle::OnRelease(TimeNs now) { exchange_.ReleaseFirst(now); }

void ReferenceOracle::OnRestart(TimeNs /*now*/) { exchange_.Restart(); }

std::string ReferenceOracle::Compare(const Exchange& exchange) {
  ++comparisons_;
  // Nobody reads these here.
  exchange_.TakeMessages(kMaker);
  for (const Product product : {Product::kFuture, Product::kOptions}) {
    exchange_.TakeTransactions(product);
    const std::vector<ReferenceExchange::Resting> expected =
        exchange_.Book(product);
    std::size_t next = 0;
    std::string difference;
    exchange.book(product).ForEachOrder([&](const Order& order) {
      if (!difference.empty()) return;
      if (next == expected.size()) {
        difference = "order " + std::to_string(order.id) +
                     " is not in the reference exchange";
        return;
      }
      const ReferenceExchange::Resting& other = expected[next++];
      if (order.id != other.id || order.instrument != other.instrument ||
          order.side != other.side || order.price.units() != other.price ||
          order.qty != other.qty) {
        difference =
            DescribeOrder(order.id, order.instrument, order.price.units(),
                          order.qty) +
            " stands where the reference exchange has " +
            DescribeOrder(other.id, other.instrument, other.price, other.qty);
      }
    });
    if (difference.empty() && next < expected.size()) {
      difference = "order " + std::to_string(expected[next].id) +
                   " is only in the reference exchange";
    }
    if (!difference.empty()) return difference;
  }
  return {};
}

}  // namespace strikeline
