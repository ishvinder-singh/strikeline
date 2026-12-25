#include "protocol/order_messages.h"

#include <cstddef>
#include <span>

#include "protocol/wire.h"

namespace strikeline {

bool IsTypeOf(Sender sender, MessageType type) {
  const MessageType first =
      sender == Sender::kClient ? MessageType::kLogon : MessageType::kLogonAck;
  const MessageType last = sender == Sender::kClient
                               ? MessageType::kReactivateQuotes
                               : MessageType::kQuotesDeleted;
  return first <= type && type <= last;
}

bool LengthFitsType(std::span<const std::byte> message) {
  const std::size_t length = message.size();
  switch (Load<MessageHeader>(message).type) {
    case MessageType::kLogon:
      return length == sizeof(Logon);
    case MessageType::kHeartbeat:
    case MessageType::kServerHeartbeat:
      return length == sizeof(Heartbeat);
    case MessageType::kMassQuote:
      return length >= sizeof(MassQuote) &&
             length ==
                 sizeof(MassQuote) +
                     Load<MassQuote>(message).entry_count * sizeof(QuoteEntry);
    case MessageType::kDeleteAllQuotes:
      return length == sizeof(DeleteAllQuotes);
    case MessageType::kNewOrder:
      return length == sizeof(NewOrder);
    case MessageType::kSetProtection:
      return length == sizeof(SetProtection);
    case MessageType::kReactivateQuotes:
      return length == sizeof(ReactivateQuotes);
    case MessageType::kLogonAck:
      return length == sizeof(LogonAck);
    case MessageType::kAck:
      return length == sizeof(Ack);
    case MessageType::kMassQuoteAck:
      return length >= sizeof(MassQuoteAck) &&
             length ==
                 MassQuoteAckLength(Load<MassQuoteAck>(message).entry_count);
    case MessageType::kReject:
      return length == sizeof(Reject);
    case MessageType::kOrderAck:
      return length == sizeof(OrderAck);
    case MessageType::kOrderDone:
      return length == sizeof(OrderDone);
    case MessageType::kFill:
      return length == sizeof(Fill);
    case MessageType::kQuotesDeleted:
      return length == sizeof(QuotesDeleted);
  }
  return false;
}

}  // namespace strikeline
