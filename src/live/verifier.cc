#include "live/verifier.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <iterator>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include "base/time.h"
#include "base/types.h"
#include "exchange/exchange_config.h"
#include "journal/journal.h"
#include "journal/records.h"
#include "live/wire_log.h"
#include "maker/hot_path.h"
#include "maker/path_messages.h"
#include "protocol/feed_decoder.h"
#include "protocol/feed_messages.h"
#include "protocol/order_messages.h"
#include "protocol/wire.h"
#include "world/world_config.h"

namespace strikeline {

Verifier::Verifier(const WorldConfig& world, std::int64_t max_position)
    : max_position_(max_position), throttle_window_(world.throttle_window) {
  for (const ParticipantConfig& participant :
       MakeExchangeConfig(world).participants) {
    limits_.push_back(participant.message_limit);
  }
  accepted_.resize(limits_.size());
}

void Verifier::Fail(const std::string& kind, TimeNs now,
                    const std::string& what) {
  constexpr int kMostOfAKind = 5;
  if (++error_counts_[kind] > kMostOfAKind) return;
  errors_.push_back(kind + ": at " + std::to_string(now) + " ns, " + what);
}

// Each actor numbers its records, also those that were lost.
void Verifier::CheckCompleteness(const JournalReader& journal,
                                 const std::string& name) {
  std::array<std::uint32_t, kActorCount + 1> numbers{};
  bool has_end = false;
  for (std::size_t i = 0; i < journal.size(); ++i) {
    const Record record = journal[i];
    const auto actor = static_cast<std::size_t>(record.actor);
    if (actor == 0 || actor > kActorCount) {
      Fail("complete", record.time, "a record of nobody in the " + name);
      return;
    }
    if (record.number != ++numbers[actor]) {
      Fail("complete", record.time,
           "record " + std::to_string(numbers[actor]) + " of actor " +
               std::to_string(actor) + " is missing in the " + name);
      numbers[actor] = record.number;
    }
    has_end = record.type == RecordType::kLosses;
    if (!has_end) continue;
    const auto losses = BodyOf<Losses>(record);
    counts_.packets_dropped +=
        static_cast<std::int64_t>(losses.packets_dropped);
    if (losses.records + losses.wire_log_entries + losses.packets_not_sent > 0)
      Fail("complete", record.time, "the " + name + " reports losses");
  }
  if (!has_end) ++counts_.killed_processes;
}

// The world

void Verifier::AddWorldJournal(const JournalReader& journal) {
  CheckCompleteness(journal, "world's journal");
  for (std::size_t i = 0; i < journal.size(); ++i) {
    const Record record = journal[i];
    switch (record.type) {
      case RecordType::kRequest:
        OnRequest(record.time, BodyOf<RequestHandled>(record));
        break;
      case RecordType::kMatch:
        OnMatch(record.time, BodyOf<MatchMade>(record));
        break;
      case RecordType::kQuoteChange:
        OnQuoteChange(record.time, BodyOf<QuoteChange>(record));
        break;
      case RecordType::kConnectionChange:
        // The end of the connection also deletes all quotes.
        all_deleted_ = true;
        counts_.logons += BodyOf<ConnectionChange>(record).is_open;
        break;
      case RecordType::kEpochStarted:
        all_deleted_ = true;
        ++counts_.epochs;
        for (auto& times : accepted_) times.clear();
        break;
      default:
        break;
    }
  }
}

void Verifier::OnQuoteChange(TimeNs now, const QuoteChange& change) {
  if (all_deleted_ && change.open_qty > 0)
    Fail("delete_all", now, "a quote appears");
  // A new order has the highest ID. No order leaves 0.
  const OrderId last = quotes_.empty() ? 0 : quotes_.back().last;
  if (change.order_id <= last) return;
  if (!quotes_.empty() && change.order_id == last + 1) {
    quotes_.back().last = change.order_id;
  } else {
    quotes_.push_back({.first = change.order_id, .last = change.order_id});
  }
}

bool Verifier::AreQuotes(const OwnOrders& orders) const {
  // The journal of a killed world may lack the last ones.
  if (quotes_.empty() || orders.last > quotes_.back().last) return true;
  const auto after = std::upper_bound(
      quotes_.begin(), quotes_.end(), orders.first,
      [](OrderId id, const OwnOrders& quotes) { return id < quotes.first; });
  return after != quotes_.begin() && std::prev(after)->last >= orders.last;
}

void Verifier::OnRequest(TimeNs now, const RequestHandled& request) {
  const auto reason = RejectReason{request.reject_reason};
  const auto type = MessageType{request.message_type};
  if (request.participant >= limits_.size()) {
    Fail("message", now, "a request of an unknown participant");
    return;
  }
  if (request.participant == kMaker) {
    if (reason == RejectReason::kThrottled) {
      ++counts_.throttled;
    } else if (request.reject_reason != 0 &&
               reason != RejectReason::kQuotesBlocked) {
      Fail("message", now,
           "message " + std::to_string(request.seq) + " was rejected for " +
               "reason " + std::to_string(request.reject_reason));
    }
  }
  if (request.reject_reason != 0 || type == MessageType::kHeartbeat) return;

  if (request.participant == kMaker) {
    if (type == MessageType::kDeleteAllQuotes) all_deleted_ = true;
    if (type == MessageType::kMassQuote) {
      all_deleted_ = false;
      ++counts_.mass_quotes;
    }
  }
  // With a limit of n, the n requests before this one cannot all be younger
  // than the window.
  const std::size_t limit = limits_[request.participant];
  std::deque<TimeNs>& times = accepted_[request.participant];
  if (limit == 0) return;
  times.push_back(now);
  if (times.size() <= limit) return;
  if (now - times.front() < throttle_window_) {
    Fail("limit", now,
         "participant " + std::to_string(request.participant) +
             " had too many messages accepted");
  }
  times.pop_front();
}

void Verifier::OnMatch(TimeNs now, const MatchMade& match) {
  matches_[match.trade_id] = match;
  if (match.resting_participant == match.incoming_participant)
    Fail("trades", now, "a participant traded with itself");
  const bool rests = match.resting_participant == kMaker;
  if (!rests && match.incoming_participant != kMaker) return;
  if (rests && all_deleted_) Fail("delete_all", now, "a quote trades");
  ++(match.instrument == kFutureId ? counts_.hedges : counts_.trades);
  const bool buys = (match.incoming_side == Side::kBid) != rests;
  std::int64_t& position = positions_[match.instrument];
  position += buys ? match.qty : -match.qty;
  fills_.push_back({.instrument = match.instrument, .value = position});
  if (match.instrument != kFutureId && std::abs(position) > max_position_) {
    Fail("max_position", now,
         "the position in option " + std::to_string(match.instrument) + " is " +
             std::to_string(position));
  }
}

// The market maker

void Verifier::AddMakerJournal(const JournalReader& journal) {
  CheckCompleteness(journal, "market maker's journal");
  received_.emplace_back();
  bool in_gap = false;
  std::map<std::uint64_t, bool> packets;  // whether line A brought it
  // The numbers of the feed begin again with an epoch.
  const auto end_epoch = [&] {
    counts_.packets += std::ssize(packets);
    counts_.only_on_line_b += std::ranges::count_if(
        packets, [](const auto& packet) { return !packet.second; });
    packets.clear();
  };
  std::uint32_t epoch = 0;
  std::uint32_t doubtful_fits = 0;  // up to the last fit
  for (std::size_t i = 0; i < journal.size(); ++i) {
    const Record record = journal[i];
    if (record.type == RecordType::kFitDone) {
      const auto fit = BodyOf<FitDone>(record);
      ++counts_.fits;
      if (fit.outcome == FitOutcome::kAccepted) ++counts_.accepted_fits;
      doubtful_fits = fit.doubtful_fits;
    }
    if (record.actor != Actor::kHotPath) continue;
    switch (record.type) {
      case RecordType::kResponseReceived: {
        const auto response = BodyOf<ResponseReceived>(record);
        if (MessageType{response.message_type} != MessageType::kFill) break;
        fill_numbers_.insert(response.seq);
        reported_fills_.push_back(
            {.time = record.time,
             .seq = response.seq,
             .position = {.instrument = response.instrument,
                          .value = response.position}});
        break;
      }
      case RecordType::kQuoteSent:
        OnQuoteSent(record.time, BodyOf<QuoteSent>(record));
        break;
      case RecordType::kAudit: {
        const auto audit = BodyOf<Audit>(record);
        audits_.push_back({.time = record.time,
                           .version = {audit.epoch, audit.last_seq},
                           .digest = audit.digest});
        break;
      }
      case RecordType::kPacketReceived: {
        const auto packet = BodyOf<PacketReceived>(record);
        if (PacketKind{packet.kind} != PacketKind::kIncremental) break;
        packets[packet.seq] |= FeedStream{packet.stream} == FeedStream::kLineA;
        break;
      }
      case RecordType::kGapOpened:
        in_gap = true;
        ++counts_.gaps;
        break;
      case RecordType::kSnapshotInstalled: {
        const auto event = BodyOf<SnapshotInstalled>(record);
        if (event.epoch != epoch) end_epoch();
        epoch = event.epoch;
        if (in_gap) ++counts_.gaps_closed_by_snapshot;
        break;
      }
      case RecordType::kGapClosed:
        in_gap = false;
        break;
      case RecordType::kFeedReceived:
        received_.back() = BodyOf<FeedReceived>(record);
        break;
      case RecordType::kKillSwitch: {
        const auto reason = BodyOf<KillSwitch>(record).reason;
        if (KillReason{static_cast<std::uint8_t>(reason)} !=
            KillReason::kOperator) {
          Fail("kill_switch", record.time,
               "it acted for reason " + std::to_string(reason));
        }
        break;
      }
      default:
        break;
    }
  }
  end_epoch();
  counts_.doubtful_fits += doubtful_fits;
}

void Verifier::OnQuoteSent(TimeNs now, const QuoteSent& quote) {
  const auto is_wrong = [](Price price) {
    return price.units() <= 0 || price.units() % TickOf(Product::kOptions) != 0;
  };
  const bool bids = quote.bid_qty > 0;
  const bool asks = quote.ask_qty > 0;
  if ((bids && is_wrong(quote.bid_price)) ||
      (asks && is_wrong(quote.ask_price)) ||
      (bids && asks && quote.bid_price >= quote.ask_price)) {
    Fail("message", now,
         "a quote for option " + std::to_string(quote.instrument) +
             " makes no sense");
  }
}

// The feed

void Verifier::AddWireLog(std::span<const std::byte> entries) {
  WireLogReader log(entries);
  std::uint64_t last_seq = 0;  // of the running snapshot
  std::uint64_t cycle = 0;
  std::uint64_t& packets = logged_packets_.emplace_back(0);
  while (const auto entry = log.Next()) {
    if (entry->header.kind != WireKind::kFeedPacket) continue;
    ++packets;
    if (CheckPacket(entry->bytes) != PacketError::kNone) continue;
    const auto header = Load<PacketHeader>(entry->bytes);
    ForEachMessage(entry->bytes, [&]<class Message>(const Message& message) {
      if constexpr (std::is_same_v<Message, OrderExecute>) {
        trades_[message.trade_id] = message;
      } else if constexpr (std::is_same_v<Message, SnapshotBegin>) {
        last_seq = message.last_seq;
        cycle = message.cycle;
      } else if constexpr (std::is_same_v<Message, SnapshotEnd>) {
        // Its beginning may be lost.
        if (message.cycle == cycle)
          snapshots_[{header.epoch, last_seq}] = message.book_digest;
      }
    });
  }
}

void Verifier::AddFitLog(std::span<const std::byte> entries) {
  WireLogReader log(entries);
  std::optional<TimeNs> told_of_others_at;
  bool lacked_room = false;
  while (const auto entry = log.Next()) {
    OwnOrders orders;
    lacked_room |= entry->header.kind == WireKind::kOwnOrdersMissing;
    if (entry->header.kind != WireKind::kOwnOrders ||
        entry->bytes.size() != sizeof(orders)) {
      continue;
    }
    std::memcpy(&orders, entry->bytes.data(), sizeof(orders));
    if (orders.empty()) continue;
    counts_.own_orders += static_cast<std::int64_t>(orders.last) -
                          static_cast<std::int64_t>(orders.first) + 1;
    if (!told_of_others_at && !AreQuotes(orders))
      told_of_others_at = entry->header.time;
  }
  // Without room, one range replaces several and covers what lies between them.
  if (told_of_others_at && !lacked_room) {
    Fail("own_orders", *told_of_others_at,
         "the fit path takes orders of others for its own");
  }
}

void Verifier::CheckFeed() {
  for (std::size_t i = 0; i < received_.size(); ++i) {
    const std::optional<FeedReceived>& feed = received_[i];
    if (!feed) continue;
    if (i < logged_packets_.size() && logged_packets_[i] != feed->received) {
      Fail("feed", 0,
           "the hot path has logged " + std::to_string(logged_packets_[i]) +
               " of " + std::to_string(feed->received) + " packets");
    }
    if (feed->receiver ==
        static_cast<std::uint64_t>(ReceiverKind::kKernelSockets))
      continue;
    counts_.bypassed += static_cast<std::int64_t>(feed->received);
    const std::uint64_t known =
        feed->received + feed->rejected + feed->unread + feed->dropped;
    if (feed->seen != known) {
      Fail("feed", 0,
           "the receiver knows of " + std::to_string(known) + " of " +
               std::to_string(feed->seen) + " packets that the filter saw");
    }
  }
}

void Verifier::Finish() {
  CheckFeed();
  counts_.audits = std::ssize(audits_);
  for (const AuditedBook& audit : audits_) {
    const auto snapshot = snapshots_.find(audit.version);
    if (snapshot == snapshots_.end() || snapshot->second != audit.digest) {
      Fail("audits", audit.time,
           "the book after packet " + std::to_string(audit.version.second) +
               " differs from the snapshot");
    }
  }
  for (const auto& [id, trade] : trades_) {
    const auto found = matches_.find(id);
    if (found == matches_.end() || found->second.price != trade.price ||
        found->second.qty != trade.qty ||
        found->second.instrument != trade.instrument ||
        found->second.incoming_side == trade.side) {
      Fail("trades", 0,
           "trade " + std::to_string(id) +
               " of the feed is not in the exchange's records");
    }
  }
  // The exchange sends each fill again until the market maker has it. So the
  // nth different number belongs to the nth fill.
  const std::vector<std::uint32_t> numbers(fill_numbers_.begin(),
                                           fill_numbers_.end());
  for (const ReportedFill& fill : reported_fills_) {
    const auto index = static_cast<std::size_t>(
        std::lower_bound(numbers.begin(), numbers.end(), fill.seq) -
        numbers.begin());
    if (index >= fills_.size() ||
        fills_[index].instrument != fill.position.instrument ||
        fills_[index].value != fill.position.value) {
      Fail("fills", fill.time,
           "message " + std::to_string(fill.seq) +
               " or the position after it differs from the exchange's records");
    }
  }
  if (numbers.size() != fills_.size()) {
    Fail("fills", 0,
         "the market maker has heard of " + std::to_string(numbers.size()) +
             " of " + std::to_string(fills_.size()) + " fills");
  }
}

}  // namespace strikeline
