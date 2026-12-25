#include "tests/protocol/describe.h"

#include <concepts>
#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

#include "base/types.h"
#include "protocol/feed_decoder.h"
#include "protocol/feed_messages.h"
#include "protocol/order_messages.h"
#include "protocol/wire.h"

namespace strikeline {
namespace {

class Text {
 public:
  explicit Text(std::string_view name) : text_(name) {}

  template <class T>
  Text& Add(std::string_view name, T value) {
    text_.append(" ").append(name).append("=");
    if constexpr (std::is_enum_v<T>) {
      text_ += std::to_string(static_cast<std::underlying_type_t<T>>(value));
    } else if constexpr (std::same_as<T, Price>) {
      text_ += std::to_string(value.units());
    } else {
      text_ += std::to_string(value);
    }
    return *this;
  }

  [[nodiscard]] std::string text() const { return text_; }

 private:
  std::string text_;
};

// Adds the fields after the header.
void AddFields(const Logon& m, Text& text) {
  text.Add("participant", m.participant)
      .Add("last_fill_seq", m.last_fill_seq)
      .Add("version", m.version);
}

void AddFields(const Heartbeat& /*m*/, Text& /*text*/) {}
void AddFields(const ServerHeartbeat& /*m*/, Text& /*text*/) {}

void AddFields(const MassQuote& m, Text& text) {
  text.Add("product", m.product).Add("entry_count", m.entry_count);
}

void AddFields(const DeleteAllQuotes& m, Text& text) {
  text.Add("product", m.product);
}

void AddFields(const NewOrder& m, Text& text) {
  text.Add("client_order_id", m.client_order_id)
      .Add("price", m.price)
      .Add("qty", m.qty)
      .Add("instrument", m.instrument)
      .Add("side", m.side)
      .Add("tif", m.tif);
}

void AddFields(const SetProtection& m, Text& text) {
  text.Add("window_ns", m.window_ns)
      .Add("volume_limit", m.volume_limit)
      .Add("product", m.product);
}

void AddFields(const ReactivateQuotes& m, Text& text) {
  text.Add("product", m.product);
}

void AddFields(const LogonAck& m, Text& text) {
  text.Add("throttle_window_ns", m.throttle_window_ns)
      .Add("throttle_limit", m.throttle_limit)
      .Add("reject_limit", m.reject_limit)
      .Add("epoch", m.epoch)
      .Add("max_quote_entries", m.max_quote_entries)
      .Add("session_id", m.session_id)
      .Add("resent_fills", m.resent_fills)
      .Add("window_used", m.window_used);
}

void AddFields(const Ack& m, Text& text) {
  text.Add("request_seq", m.request_seq).Add("count", m.count);
}

void AddFields(const MassQuoteAck& m, Text& text) {
  text.Add("first_order_id", m.first_order_id)
      .Add("request_seq", m.request_seq)
      .Add("entry_count", m.entry_count);
}

void AddFields(const Reject& m, Text& text) {
  text.Add("request_seq", m.request_seq).Add("reason", m.reason);
}

void AddFields(const OrderAck& m, Text& text) {
  text.Add("client_order_id", m.client_order_id)
      .Add("order_id", m.order_id)
      .Add("request_seq", m.request_seq)
      .Add("status", m.status);
}

void AddFields(const OrderDone& m, Text& text) {
  text.Add("client_order_id", m.client_order_id)
      .Add("unfilled_qty", m.unfilled_qty)
      .Add("reason", m.reason);
}

void AddFields(const Fill& m, Text& text) {
  text.Add("order_id", m.order_id)
      .Add("client_order_id", m.client_order_id)
      .Add("trade_id", m.trade_id)
      .Add("price", m.price)
      .Add("qty", m.qty)
      .Add("leaves_qty", m.leaves_qty)
      .Add("instrument", m.instrument)
      .Add("side", m.side)
      .Add("is_quote", m.is_quote);
}

void AddFields(const QuotesDeleted& m, Text& text) {
  text.Add("count", m.count).Add("product", m.product).Add("reason", m.reason);
}

template <class M>
std::string DescribeAs(std::string_view name,
                       std::span<const std::byte> message, HeaderText header) {
  Text text(name);
  const M m = Load<M>(message);
  if (header == HeaderText::kInclude) {
    text.Add("length", m.header.length)
        .Add("type", m.header.type)
        .Add("flags", m.header.flags)
        .Add("seq", m.header.seq)
        .Add("send_time_ns", m.header.send_time_ns);
  }
  AddFields(m, text);
  return text.text();
}

std::string QuoteEntries(std::span<const std::byte> message) {
  std::string lines;
  for (auto rest = message.subspan(sizeof(MassQuote)); !rest.empty();
       rest = rest.subspan(sizeof(QuoteEntry))) {
    const auto entry = Load<QuoteEntry>(rest);
    lines += "\n" + Text("QuoteEntry")
                        .Add("instrument", entry.instrument)
                        .Add("sides", entry.sides)
                        .Add("bid_price", entry.bid_price)
                        .Add("bid_qty", entry.bid_qty)
                        .Add("ask_price", entry.ask_price)
                        .Add("ask_qty", entry.ask_qty)
                        .text();
  }
  return lines;
}

std::string StatusBytes(std::span<const std::byte> message) {
  std::string list = " status=";
  const std::size_t count = Load<MassQuoteAck>(message).entry_count;
  for (std::size_t i = 0; i < count; ++i) {
    if (i > 0) list += ",";
    list += std::to_string(
        std::to_integer<unsigned>(message[sizeof(MassQuoteAck) + i]));
  }
  return list;
}

}  // namespace

std::string Describe(const OrderAdd& m) {
  return Text("OrderAdd")
      .Add("side", m.side)
      .Add("instrument", m.instrument)
      .Add("order_id", m.order_id)
      .Add("price", m.price)
      .Add("qty", m.qty)
      .text();
}

std::string Describe(const OrderDelete& m) {
  return Text("OrderDelete")
      .Add("side", m.side)
      .Add("instrument", m.instrument)
      .Add("order_id", m.order_id)
      .text();
}

std::string Describe(const OrderReduce& m) {
  return Text("OrderReduce")
      .Add("side", m.side)
      .Add("instrument", m.instrument)
      .Add("order_id", m.order_id)
      .Add("new_qty", m.new_qty)
      .text();
}

std::string Describe(const OrderExecute& m) {
  return Text("OrderExecute")
      .Add("side", m.side)
      .Add("instrument", m.instrument)
      .Add("order_id", m.order_id)
      .Add("trade_id", m.trade_id)
      .Add("price", m.price)
      .Add("qty", m.qty)
      .text();
}

std::string Describe(const SnapshotBegin& m) {
  return Text("SnapshotBegin")
      .Add("order_count", m.order_count)
      .Add("last_seq", m.last_seq)
      .Add("cycle", m.cycle)
      .text();
}

std::string Describe(const SnapshotEnd& m) {
  return Text("SnapshotEnd")
      .Add("order_count", m.order_count)
      .Add("cycle", m.cycle)
      .Add("book_digest", m.book_digest)
      .text();
}

std::string DescribeMessage(std::span<const std::byte> message,
                            HeaderText header) {
  switch (Load<MessageHeader>(message).type) {
    case MessageType::kLogon:
      return DescribeAs<Logon>("Logon", message, header);
    case MessageType::kHeartbeat:
      return DescribeAs<Heartbeat>("Heartbeat", message, header);
    case MessageType::kMassQuote:
      return DescribeAs<MassQuote>("MassQuote", message, header) +
             QuoteEntries(message);
    case MessageType::kDeleteAllQuotes:
      return DescribeAs<DeleteAllQuotes>("DeleteAllQuotes", message, header);
    case MessageType::kNewOrder:
      return DescribeAs<NewOrder>("NewOrder", message, header);
    case MessageType::kSetProtection:
      return DescribeAs<SetProtection>("SetProtection", message, header);
    case MessageType::kReactivateQuotes:
      return DescribeAs<ReactivateQuotes>("ReactivateQuotes", message, header);
    case MessageType::kLogonAck:
      return DescribeAs<LogonAck>("LogonAck", message, header);
    case MessageType::kServerHeartbeat:
      return DescribeAs<ServerHeartbeat>("Heartbeat", message, header);
    case MessageType::kAck:
      return DescribeAs<Ack>("Ack", message, header);
    case MessageType::kMassQuoteAck:
      return DescribeAs<MassQuoteAck>("MassQuoteAck", message, header) +
             StatusBytes(message);
    case MessageType::kReject:
      return DescribeAs<Reject>("Reject", message, header);
    case MessageType::kOrderAck:
      return DescribeAs<OrderAck>("OrderAck", message, header);
    case MessageType::kOrderDone:
      return DescribeAs<OrderDone>("OrderDone", message, header);
    case MessageType::kFill:
      return DescribeAs<Fill>("Fill", message, header);
    case MessageType::kQuotesDeleted:
      return DescribeAs<QuotesDeleted>("QuotesDeleted", message, header);
  }
  return "unknown message";
}

std::string DescribePacketHeader(std::span<const std::byte> packet) {
  const auto header = Load<PacketHeader>(packet);
  return Text("PacketHeader")
      .Add("seq", header.seq)
      .Add("send_time_ns", header.send_time_ns)
      .Add("epoch", header.epoch)
      .Add("length", header.length)
      .Add("channel", header.channel)
      .Add("kind", header.kind)
      .Add("msg_count", header.msg_count)
      .Add("flags", header.flags)
      .text();
}

std::vector<std::string> DescribePacket(std::span<const std::byte> packet) {
  std::vector<std::string> lines;
  ForEachMessage(packet, [&lines](const auto& message) {
    lines.push_back(Describe(message));
  });
  return lines;
}

}  // namespace strikeline
