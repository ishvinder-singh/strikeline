#include "sim/results.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <numeric>
#include <string>
#include <vector>

#include "base/time.h"
#include "base/types.h"
#include "journal/journal.h"
#include "journal/records.h"
#include "maker/hot_path.h"
#include "pricing/contracts.h"
#include "pricing/svi.h"
#include "pricing/vol_surface.h"
#include "protocol/order_messages.h"
#include "sim/sim_config.h"
#include "world/world_config.h"

namespace strikeline {
namespace {

// What the market maker gains by one contract that it buys or sells.
double Edge(Side side, double value, Price price) {
  return side == Side::kBid ? value - price.units() : price.units() - value;
}

}  // namespace

ResultsObserver::ResultsObserver(const SimConfig& config)
    : contracts_(MakeContracts(config.world)),
      surface_(MakeSurface(config.world)),
      values_(contracts_.option_count() + 1),
      quotes_(2 * values_.size()) {
  results_.sides = std::ssize(quotes_) - 2;
}

void ResultsObserver::OnRecord(const Record& record) {
  AdvanceTo(record.time);
  switch (record.type) {
    case RecordType::kFutureMove:
      future_ = BodyOf<FutureMove>(record).new_value;
      Reprice();
      break;
    case RecordType::kSurfaceChange:
      surface_.factor = BodyOf<SurfaceChange>(record).factor;
      Reprice();
      break;
    case RecordType::kMatch:
      OnMatch(BodyOf<MatchMade>(record));
      break;
    case RecordType::kQuoteChange:
      OnQuoteChange(BodyOf<QuoteChange>(record));
      break;
    case RecordType::kRequest: {
      const auto request = BodyOf<RequestHandled>(record);
      if (request.participant != kMaker || request.reject_reason != 0) break;
      results_.rejected_sides += request.rejected_sides;
      if (MessageType{request.message_type} == MessageType::kDeleteAllQuotes)
        DeleteAll();
      break;
    }
    case RecordType::kQuoteSent: {
      const auto quote = BodyOf<QuoteSent>(record);
      if (quote.bid_qty > 0) ++results_.sent_sides;
      if (quote.ask_qty > 0) ++results_.sent_sides;
      break;
    }
    case RecordType::kFitDone:
      ++results_.fits;
      if (BodyOf<FitDone>(record).outcome != FitOutcome::kAccepted)
        ++results_.rejected_fits;
      break;
    case RecordType::kCurveAccepted:
      OnCurve(BodyOf<CurveAccepted>(record));
      break;
    case RecordType::kMakerStateChange:
      is_quoting_ =
          MakerState{static_cast<std::uint8_t>(
              BodyOf<MakerStateChange>(record).state)} == MakerState::kQuoting;
      break;
    case RecordType::kGapOpened:
      if (record.actor != Actor::kHotPath) break;
      ++results_.gaps;
      if (is_quoting_) ++results_.gaps_while_quoting;
      break;
    case RecordType::kProtectionActed:
    case RecordType::kConnectionChange:
    case RecordType::kEpochStarted:
      DeleteAll();
      break;
    default:
      break;
  }
}

MakerResults ResultsObserver::ResultsAt(TimeNs now) const {
  ResultsObserver end = *this;
  end.AdvanceTo(now);
  if (end.stale_ > 0) end.EndEpisode();
  end.results_.duration = now;
  if (vol_errors_ > 0) {
    end.results_.mean_vol_error =
        vol_error_sum_ / static_cast<double>(vol_errors_);
  }
  return end.results_;
}

void ResultsObserver::AdvanceTo(TimeNs time) {
  const TimeNs passed = time - now_;
  results_.live_time += passed * live_;
  results_.good_live_time += passed * (live_ - stale_);
  now_ = time;
}

void ResultsObserver::Reprice() {
  for (std::size_t i = 1; i < values_.size(); ++i) {
    const auto option = static_cast<InstrumentId>(i);
    values_[i] = PriceOption(contracts_, contracts_.option(option), surface_,
                             future_.units())
                     .value;
    for (const Side side : kSides) {
      Quote changed = quotes_[IndexOf(option, side)];
      changed.is_stale =
          changed.is_live && Edge(side, values_[i], changed.price) < 0;
      Replace(IndexOf(option, side), changed);
    }
  }
  EndOrBeginEpisode();
}

void ResultsObserver::OnQuoteChange(const QuoteChange& change) {
  if (change.participant != kMaker) return;
  const bool is_live = change.order_id != 0;
  const double value = values_.at(change.instrument);
  Replace(IndexOf(change.instrument, change.side),
          {.price = change.price,
           .is_live = is_live,
           .is_stale = is_live && Edge(change.side, value, change.price) < 0});
  EndOrBeginEpisode();
}

void ResultsObserver::DeleteAll() {
  for (std::size_t i = 0; i < quotes_.size(); ++i) Replace(i, {});
  EndOrBeginEpisode();
}

void ResultsObserver::Replace(std::size_t index, const Quote& quote) {
  Quote& old = quotes_[index];
  live_ += static_cast<int>(quote.is_live) - static_cast<int>(old.is_live);
  stale_ += static_cast<int>(quote.is_stale) - static_cast<int>(old.is_stale);
  old = quote;
}

void ResultsObserver::EndOrBeginEpisode() {
  if (stale_ > 0 && !is_in_episode_) {
    is_in_episode_ = true;
    episode_start_ = now_;
    episode_is_hit_ = false;
  } else if (stale_ == 0 && is_in_episode_) {
    EndEpisode();
  }
}

void ResultsObserver::EndEpisode() {
  is_in_episode_ = false;
  results_.episodes.push_back(now_ - episode_start_);
  if (episode_is_hit_) ++results_.hit_episodes;
}

void ResultsObserver::OnMatch(const MatchMade& match) {
  if (match.incoming_participant == kMaker) {
    const double distance =
        -Edge(match.incoming_side, future_.units(), match.price);
    results_.hedge_contracts += match.qty;
    results_.hedge_ticks += distance / TickOf(Product::kFuture) * match.qty;
  }
  if (match.resting_participant != kMaker) return;
  const Side side = match.incoming_side == Side::kBid ? Side::kAsk : Side::kBid;
  const double edge =
      Edge(side, values_.at(match.instrument), match.price) * match.qty;
  if (match.incoming_participant == kTakers) {
    ++results_.ordinary_trades;
    results_.ordinary_contracts += match.qty;
    results_.ordinary_edge += edge;
  } else {
    ++results_.sniper_trades;
    results_.sniper_contracts += match.qty;
    results_.sniper_edge += edge;
    episode_is_hit_ = true;
  }
}

void ResultsObserver::OnCurve(const CurveAccepted& accepted) {
  const SviCurve curve{.a = accepted.a,
                       .b = accepted.b,
                       .rho = accepted.rho,
                       .m = accepted.m,
                       .sigma = accepted.sigma};
  const auto expiry = static_cast<std::size_t>(accepted.expiry);
  const double years = contracts_.expiries()[expiry].years;
  for (std::size_t i = 1; i <= contracts_.option_count(); ++i) {
    const OptionContract& option =
        contracts_.option(static_cast<InstrumentId>(i));
    if (option.expiry != expiry || option.type != OptionType::kCall) continue;
    const double strike = option.strike.units();
    const double k = std::log(strike / future_.units());
    const double error =
        100 * std::abs(std::sqrt(curve.Variance(k) / years) -
                       std::sqrt(surface_.Variance(expiry, years, k) / years));
    ++vol_errors_;
    vol_error_sum_ += error;
    results_.largest_vol_error = std::max(results_.largest_vol_error, error);
  }
}

MakerResults ComputeResults(const SimConfig& config,
                            const JournalReader& journal) {
  ResultsObserver observer(config);
  for (std::size_t i = 0; i < journal.size(); ++i)
    observer.OnRecord(journal[i]);
  return observer.ResultsAt(config.world.duration);
}

TimeNs EpisodeQuantile(std::vector<TimeNs> episodes, std::int64_t percent) {
  if (episodes.empty()) return 0;
  std::ranges::sort(episodes);
  return episodes[static_cast<std::size_t>(
      (std::ssize(episodes) * percent + 99) / 100 - 1)];
}

std::string ToJson(const MakerResults& results) {
  const auto quantile = [&results](std::int64_t percent) {
    return EpisodeQuantile(results.episodes, percent);
  };
  std::string json;
  const auto add_text = [&json](const char* name, const std::string& number) {
    json += json.empty() ? "{" : ", ";
    json += std::string("\"") + name + "\": " + number;
  };
  const auto add = [&](const char* name, std::int64_t number) {
    add_text(name, std::to_string(number));
  };
  const auto add_real = [&](const char* name, double number) {
    std::array<char, 40> text{};
    std::snprintf(text.data(), text.size(), "%.17g", number);
    add_text(name, text.data());
  };
  add("ordinary_trades", results.ordinary_trades);
  add("ordinary_contracts", results.ordinary_contracts);
  add_real("ordinary_edge", results.ordinary_edge);
  add("sniper_trades", results.sniper_trades);
  add("sniper_contracts", results.sniper_contracts);
  add_real("sniper_edge", results.sniper_edge);
  add("sent_sides", results.sent_sides);
  add("rejected_sides", results.rejected_sides);
  add("fits", results.fits);
  add("rejected_fits", results.rejected_fits);
  add_real("mean_vol_error", results.mean_vol_error);
  add_real("largest_vol_error", results.largest_vol_error);
  add("hedge_contracts", results.hedge_contracts);
  add_real("hedge_ticks", results.hedge_ticks);
  add("gaps", results.gaps);
  add("gaps_while_quoting", results.gaps_while_quoting);
  add("duration", results.duration);
  add("sides", results.sides);
  add("live_time", results.live_time);
  add("good_live_time", results.good_live_time);
  add("stale_time", std::accumulate(results.episodes.begin(),
                                    results.episodes.end(), TimeNs{0}));
  add("episodes", std::ssize(results.episodes));
  add("hit_episodes", results.hit_episodes);
  add("median_episode", quantile(50));
  add("p99_episode", quantile(99));
  add("longest_episode", quantile(100));
  return json + "}";
}

}  // namespace strikeline
