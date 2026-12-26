#include "view/view_state.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

#include "base/time.h"
#include "base/types.h"
#include "feed/feed_handler.h"
#include "journal/records.h"
#include "maker/hot_path.h"
#include "maker/message_budget.h"
#include "pricing/contracts.h"
#include "pricing/svi.h"
#include "protocol/feed_messages.h"
#include "protocol/order_messages.h"
#include "sim/sim_config.h"
#include "world/world_config.h"

namespace strikeline {
namespace {

SviCurve CurveOf(const CurveAccepted& curve) {
  return {.a = curve.a,
          .b = curve.b,
          .rho = curve.rho,
          .m = curve.m,
          .sigma = curve.sigma};
}

// The one that the market maker has for itself.
MessageBudget MakeBudget(const SimConfig& config) {
  return MessageBudget(
      {.limit = static_cast<std::uint32_t>(config.world.throttle_limit),
       .window = config.world.throttle_window,
       .jitter_allowance = config.maker.jitter_allowance,
       .backoff = config.maker.throttle_backoff});
}

void Follow(const Record& record, MessageBudget& budget) {
  if (record.type == RecordType::kResponseReceived) {
    const auto response = BodyOf<ResponseReceived>(record);
    if (MessageType{response.message_type} == MessageType::kReject &&
        RejectReason{response.code} == RejectReason::kThrottled) {
      budget.OnThrottled(record.time);
    }
  }
  std::uint32_t available = 0;
  if (record.type == RecordType::kRequestSent) {
    budget.OnSend(record.time);
    available = BodyOf<RequestSent>(record).available;
  } else if (record.type == RecordType::kPolicyRun) {
    available = BodyOf<PolicyRun>(record).available;
  } else {
    return;
  }
  // They differ after a logon, at which the exchange has said how many requests
  // count. This is not in the journal. In a live run, they also differ for some
  // microseconds, because the clocks of the two programs are not known exactly.
  constexpr TimeNs kClockError = 100 * kMicrosecond;
  if (available <
          budget.Available(std::max(record.time - kClockError, TimeNs{0})) ||
      available > budget.Available(record.time + kClockError)) {
    budget.OnLogon(record.time,
                   budget.limit() - std::min(available, budget.limit()));
  }
}

bool IsDeleteAll(std::uint8_t message_type) {
  return MessageType{message_type} == MessageType::kDeleteAllQuotes;
}

// By a sniper.
bool IsHit(const Record& record, const WorldConfig& world) {
  if (record.type != RecordType::kMatch) return false;
  const auto match = BodyOf<MatchMade>(record);
  return match.resting_participant == kMaker &&
         match.incoming_participant >= kFirstQuoter + world.quoters;
}

}  // namespace

bool IsUsable(const Record& record, const Contracts& contracts,
              TimeNs previous) {
  // So long that no sum of times can overflow: 11 days.
  constexpr TimeNs kLatest = 1'000'000 * kSecond;
  if (record.time < previous || record.time > kLatest) return false;
  const auto is_option = [&](InstrumentId id) {
    return id >= 1 && id <= contracts.option_count();
  };
  const auto is_side = [](Side side) {
    return side == Side::kBid || side == Side::kAsk;
  };
  const auto is_expiry = [&](std::uint64_t expiry) {
    return expiry < contracts.expiries().size();
  };
  const auto is_channel = [](Product channel) {
    return channel == Product::kFuture || channel == Product::kOptions;
  };
  switch (record.type) {
    case RecordType::kFutureMove:
      return BodyOf<FutureMove>(record).new_value.units() > 0;
    case RecordType::kSurfaceChange: {
      const double factor = BodyOf<SurfaceChange>(record).factor;
      return factor >= kLowestSurfaceFactor && factor <= kHighestSurfaceFactor;
    }
    case RecordType::kQuoteChange: {
      const auto change = BodyOf<QuoteChange>(record);
      return is_option(change.instrument) && is_side(change.side);
    }
    case RecordType::kMatch: {
      const auto match = BodyOf<MatchMade>(record);
      return (match.instrument == kFutureId || is_option(match.instrument)) &&
             is_side(match.incoming_side);
    }
    case RecordType::kQuoteSent:
      return is_option(BodyOf<QuoteSent>(record).instrument);
    case RecordType::kPacketReceived: {
      const auto packet = BodyOf<PacketReceived>(record);
      return is_channel(packet.channel) && packet.stream < kFeedStreamCount;
    }
    case RecordType::kGapOpened:
    case RecordType::kGapClosed:
    case RecordType::kSnapshotInstalled:
      return is_channel(BodyOf<GapOpened>(record).channel);
    case RecordType::kMakerStateChange:
      return BodyOf<MakerStateChange>(record).state <=
             static_cast<std::uint32_t>(MakerState::kQuoting);
    case RecordType::kFitDone:
      return is_expiry(BodyOf<FitDone>(record).expiry);
    case RecordType::kFitPoint: {
      const auto point = BodyOf<FitPoint>(record);
      return is_expiry(point.expiry) && std::isfinite(point.k) &&
             std::isfinite(point.variance);
    }
    case RecordType::kCurveAccepted: {
      const auto curve = BodyOf<CurveAccepted>(record);
      // The market maker has checked it for all strikes, so also for this one.
      return is_expiry(curve.expiry) &&
             HasNoButterflyArbitrage(CurveOf(curve), 0, 0);
    }
    default:
      return true;
  }
}

RunObserver::RunObserver(const SimConfig& config)
    : world_(config.world),
      results_(config),
      budget_(MakeBudget(config)),
      hits_(2 * results_.contracts().option_count(), kNever),
      expiries_(results_.contracts().expiries().size()) {}

void RunObserver::OnRecord(const Record& record) {
  results_.OnRecord(record);
  Follow(record, budget_);
  switch (record.type) {
    case RecordType::kMakerStateChange:
      maker_ = MakerState{
          static_cast<std::uint8_t>(BodyOf<MakerStateChange>(record).state)};
      break;
    case RecordType::kQuoteSent:
      entries_.push_back(BodyOf<QuoteSent>(record));
      break;
    case RecordType::kRequestSent:
      OnRequestSent(BodyOf<RequestSent>(record));
      break;
    case RecordType::kRequest: {
      const auto handled = BodyOf<RequestHandled>(record);
      if (handled.participant != kMaker) break;
      std::erase_if(requests_, [&](const Request& request) {
        return request.seq == handled.seq;
      });
      break;
    }
    case RecordType::kEpochStarted:
      for (FeedObserver& feed : feeds_) feed.shown.state = FeedState::kWaiting;
      requests_.clear();
      break;
    case RecordType::kConnectionChange:
      requests_.clear();
      break;
    case RecordType::kQuoteChange: {
      // A new quote. The rest of one that was hit still counts as hit.
      const auto change = BodyOf<QuoteChange>(record);
      TimeNs& hit = hits_[IndexOf(change.instrument, change.side)];
      if (change.participant == kMaker && hit != record.time) hit = kNever;
      break;
    }
    case RecordType::kMatch:
      if (IsHit(record, world_)) {
        const auto match = BodyOf<MatchMade>(record);
        if (match.instrument != kFutureId) {
          hits_[IndexOf(match.instrument, Opposite(match.incoming_side))] =
              record.time;
        }
      }
      break;
    case RecordType::kPacketReceived:
      OnPacket(BodyOf<PacketReceived>(record));
      break;
    case RecordType::kGapOpened: {
      ViewState::Feed& feed = FeedOf(BodyOf<GapOpened>(record).channel).shown;
      feed.state = FeedState::kGap;
      ++feed.gaps;
      break;
    }
    case RecordType::kGapClosed:
      FeedOf(BodyOf<GapClosed>(record).channel).shown.state =
          FeedState::kInSync;
      break;
    case RecordType::kSnapshotInstalled: {
      const auto snapshot = BodyOf<SnapshotInstalled>(record);
      FeedObserver& feed = FeedOf(snapshot.channel);
      if (feed.shown.state == FeedState::kWaiting)
        feed.Restart(snapshot.next_seq);
      feed.shown.state = FeedState::kInSync;
      break;
    }
    case RecordType::kFitDone: {
      const auto fit = BodyOf<FitDone>(record);
      expiries_[fit.expiry].points.clear();
      expiries_[fit.expiry].outcome = fit.outcome;
      break;
    }
    case RecordType::kFitPoint: {
      const auto point = BodyOf<FitPoint>(record);
      expiries_[static_cast<std::size_t>(point.expiry)].points.push_back(
          {point.k, point.variance});
      break;
    }
    case RecordType::kCurveAccepted: {
      const auto curve = BodyOf<CurveAccepted>(record);
      expiries_[static_cast<std::size_t>(curve.expiry)].curve = CurveOf(curve);
      break;
    }
    default:
      break;
  }
}

void RunObserver::OnRequestSent(const RequestSent& sent) {
  Request request{.seq = sent.seq,
                  .concerns_all = IsDeleteAll(sent.message_type),
                  .sides = {}};
  for (const QuoteSent& entry : entries_) {
    if ((entry.sides & QuoteEntry::kBidBit) != 0)
      request.sides.push_back(IndexOf(entry.instrument, Side::kBid));
    if ((entry.sides & QuoteEntry::kAskBit) != 0)
      request.sides.push_back(IndexOf(entry.instrument, Side::kAsk));
  }
  entries_.clear();
  if (request.concerns_all || !request.sides.empty())
    requests_.push_back(std::move(request));
}

void RunObserver::OnPacket(const PacketReceived& packet) {
  if (PacketKind{packet.kind} != PacketKind::kIncremental) return;
  FeedObserver& feed = FeedOf(packet.channel);
  // The first packet of all is enough for a book.
  if (feed.shown.state == FeedState::kWaiting && packet.seq == 1) {
    feed.Restart(1);
    feed.shown.state = FeedState::kInSync;
  }
  // A larger hole is a new start.
  constexpr std::uint64_t kLargestHole = 1'000;
  const bool is_next = packet.seq >= feed.next_seq;
  if (is_next) {
    if (feed.next_seq != 0 && packet.seq - feed.next_seq <= kLargestHole) {
      for (std::uint64_t seq = feed.next_seq; seq < packet.seq; ++seq)
        feed.missing.insert(seq);
    }
    feed.next_seq = packet.seq + 1;
  }
  if (is_next || feed.missing.erase(packet.seq) > 0)
    ++feed.shown.first_arrivals[packet.stream == 0 ? 0 : 1];
}

ViewState RunObserver::StateAt(TimeNs now) const {
  constexpr TimeNs kHitTime = 100 * kMillisecond;
  ViewState state{.time = now,
                  .future = results_.future(),
                  .surface = results_.surface(),
                  .maker = maker_,
                  .quotes = {},
                  .expiries = expiries_,
                  .available = budget_.Available(now),
                  .feeds = {feeds_[0].shown, feeds_[1].shown},
                  .results = results_.ResultsAt(now)};
  std::vector<bool> replaced(hits_.size());
  for (const Request& request : requests_) {
    if (request.concerns_all) replaced.assign(replaced.size(), true);
    for (const std::size_t side : request.sides) replaced[side] = true;
  }
  state.quotes.resize(results_.contracts().option_count());
  for (std::size_t i = 0; i < state.quotes.size(); ++i) {
    const auto option = static_cast<InstrumentId>(i + 1);
    for (const Side side : kSides) {
      const ResultsObserver::Quote& quote = results_.quote(option, side);
      const std::size_t index = IndexOf(option, side);
      ViewState::Quote& shown = state.quotes[i][strikeline::IndexOf(side)];
      shown.price = quote.price;
      if (hits_[index] != kNever && now - hits_[index] < kHitTime) {
        shown.state = QuoteState::kHit;
      } else if (!quote.is_live) {
        shown.state = QuoteState::kEmpty;
      } else if (replaced[index]) {
        shown.state = QuoteState::kReplacing;
      } else {
        shown.state = quote.is_stale ? QuoteState::kStale : QuoteState::kFresh;
      }
    }
  }
  return state;
}

HistoryObserver::HistoryObserver(const SimConfig& config)
    : world_(config.world), budget_(MakeBudget(config)) {
  history_.budget.push_back({.time = 0, .available = budget_.limit()});
}

// Messages become available again without a record.
void HistoryObserver::AdvanceBudget(TimeNs now) {
  while (true) {
    const History::Budget last = history_.budget.back();
    const TimeNs next = budget_.WhenAvailable(last.time, last.available + 1);
    if (next > now) return;
    history_.budget.push_back(
        {.time = next, .available = budget_.Available(next)});
  }
}

void HistoryObserver::OnRecord(const Record& record) {
  AdvanceBudget(record.time);
  Follow(record, budget_);
  const std::uint32_t available = budget_.Available(record.time);
  if (available != history_.budget.back().available)
    history_.budget.push_back({.time = record.time, .available = available});
  if (record.type == RecordType::kFutureMove)
    history_.moves.push_back(record.time);
  if (record.type == RecordType::kGapOpened && record.actor == Actor::kHotPath)
    history_.gaps.push_back(record.time);
  if (record.type == RecordType::kRequestSent &&
      IsDeleteAll(BodyOf<RequestSent>(record).message_type)) {
    history_.deletions.push_back(record.time);
  }
  if (IsHit(record, world_)) history_.hits.push_back(record.time);
}

ViewedRun::ViewedRun(SimConfig config)
    : config_(std::move(config)),
      contracts_(MakeContracts(config_.world)),
      history_(config_),
      observer_(config_) {}

void ViewedRun::Add(const Record& record) {
  // Every run begins with the price of the future.
  const bool is_early =
      records_.empty() && record.type != RecordType::kFutureMove;
  if (is_early || !IsUsable(record, contracts_, end())) {
    ++left_out_;
    return;
  }
  records_.push_back(record);
  history_.OnRecord(record);
}

ViewState ViewedRun::StateAt(TimeNs time) {
  if (next_ > 0 && records_[next_ - 1].time > time) {
    observer_ = RunObserver(config_);
    next_ = 0;
  }
  while (next_ < records_.size() && records_[next_].time <= time)
    observer_.OnRecord(records_[next_++]);
  return observer_.StateAt(time);
}

}  // namespace strikeline
