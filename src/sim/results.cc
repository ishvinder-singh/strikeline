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

// Follows the market maker's quotes and the true values through a journal.
class Observer {
 public:
  explicit Observer(const SimConfig& config)
      : contracts_(MakeContracts(config.world)),
        surface_(MakeSurface(config.world)),
        values_(contracts_.option_count() + 1),
        sides_(2 * values_.size()) {
    results_.duration = config.world.duration;
    results_.sides = std::ssize(sides_) - 2;
  }

  void OnRecord(const Record& record) {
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
        is_quoting_ = MakerState{static_cast<std::uint8_t>(
                          BodyOf<MakerStateChange>(record).state)} ==
                      MakerState::kQuoting;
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

  MakerResults Finish() {
    AdvanceTo(results_.duration);
    if (stale_ > 0) EndEpisode();
    if (vol_errors_ > 0) {
      results_.mean_vol_error =
          vol_error_sum_ / static_cast<double>(vol_errors_);
    }
    return results_;
  }

 private:
  struct QuoteSide {
    Price price = {};
    bool is_live = false;
    bool is_stale = false;
  };

  static std::size_t IndexOf(InstrumentId option, Side side) {
    return 2 * std::size_t{option} + (side == Side::kBid ? 0 : 1);
  }
  // Of one contract that the market maker buys or sells.
  static double Edge(Side side, double value, Price price) {
    return side == Side::kBid ? value - price.units() : price.units() - value;
  }

  void AdvanceTo(TimeNs time) {
    const TimeNs passed = time - now_;
    results_.live_time += passed * live_;
    results_.good_live_time += passed * (live_ - stale_);
    now_ = time;
  }

  void Reprice() {
    for (std::size_t i = 1; i < values_.size(); ++i) {
      const auto option = static_cast<InstrumentId>(i);
      values_[i] = PriceOption(contracts_, contracts_.option(option), surface_,
                               future_.units())
                       .value;
      for (const Side side : kSides) {
        QuoteSide changed = sides_[IndexOf(option, side)];
        changed.is_stale =
            changed.is_live && Edge(side, values_[i], changed.price) < 0;
        Replace(IndexOf(option, side), changed);
      }
    }
    EndOrBeginEpisode();
  }

  void OnQuoteChange(const QuoteChange& change) {
    if (change.participant != kMaker) return;
    const bool is_live = change.order_id != 0;
    const double value = values_.at(change.instrument);
    Replace(
        IndexOf(change.instrument, change.side),
        {.price = change.price,
         .is_live = is_live,
         .is_stale = is_live && Edge(change.side, value, change.price) < 0});
    EndOrBeginEpisode();
  }

  void DeleteAll() {
    for (std::size_t i = 0; i < sides_.size(); ++i) Replace(i, {});
    EndOrBeginEpisode();
  }

  void Replace(std::size_t index, const QuoteSide& side) {
    QuoteSide& old = sides_[index];
    live_ += static_cast<int>(side.is_live) - static_cast<int>(old.is_live);
    stale_ += static_cast<int>(side.is_stale) - static_cast<int>(old.is_stale);
    old = side;
  }

  void EndOrBeginEpisode() {
    if (stale_ > 0 && !is_in_episode_) {
      is_in_episode_ = true;
      episode_start_ = now_;
      episode_is_hit_ = false;
    } else if (stale_ == 0 && is_in_episode_) {
      EndEpisode();
    }
  }
  void EndEpisode() {
    is_in_episode_ = false;
    results_.episodes.push_back(now_ - episode_start_);
    if (episode_is_hit_) ++results_.hit_episodes;
  }

  void OnMatch(const MatchMade& match) {
    if (match.incoming_participant == kMaker) {
      const double distance =
          -Edge(match.incoming_side, future_.units(), match.price);
      results_.hedge_contracts += match.qty;
      results_.hedge_ticks += distance / TickOf(Product::kFuture) * match.qty;
    }
    if (match.resting_participant != kMaker) return;
    const Side side =
        match.incoming_side == Side::kBid ? Side::kAsk : Side::kBid;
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

  void OnCurve(const CurveAccepted& accepted) {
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
          100 *
          std::abs(std::sqrt(curve.Variance(k) / years) -
                   std::sqrt(surface_.Variance(expiry, years, k) / years));
      ++vol_errors_;
      vol_error_sum_ += error;
      results_.largest_vol_error = std::max(results_.largest_vol_error, error);
    }
  }

  Contracts contracts_;
  VolSurface surface_;
  Price future_ = {};
  std::vector<double> values_;    // by the option's ID
  std::vector<QuoteSide> sides_;  // see IndexOf()

  TimeNs now_ = 0;
  std::int64_t live_ = 0;  // sides with a quote
  std::int64_t stale_ = 0;
  bool is_quoting_ = false;
  bool is_in_episode_ = false;
  bool episode_is_hit_ = false;
  TimeNs episode_start_ = 0;
  std::int64_t vol_errors_ = 0;
  double vol_error_sum_ = 0;
  MakerResults results_;
};

}  // namespace

MakerResults ComputeResults(const SimConfig& config,
                            const JournalReader& journal) {
  Observer observer(config);
  for (std::size_t i = 0; i < journal.size(); ++i)
    observer.OnRecord(journal[i]);
  return observer.Finish();
}

std::string ToJson(const MakerResults& results) {
  std::vector<TimeNs> lengths = results.episodes;
  std::ranges::sort(lengths);
  // The smallest length that at least this share does not exceed.
  const auto quantile = [&lengths](std::size_t percent) {
    return lengths.empty() ? 0
                           : lengths[(lengths.size() * percent + 99) / 100 - 1];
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
  add("stale_time", std::accumulate(lengths.begin(), lengths.end(), TimeNs{0}));
  add("episodes", std::ssize(lengths));
  add("hit_episodes", results.hit_episodes);
  add("median_episode", quantile(50));
  add("p99_episode", quantile(99));
  add("longest_episode", quantile(100));
  return json + "}";
}

}  // namespace strikeline
