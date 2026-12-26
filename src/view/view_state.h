#ifndef STRIKELINE_VIEW_VIEW_STATE_H_
#define STRIKELINE_VIEW_VIEW_STATE_H_

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <set>
#include <vector>

#include "base/time.h"
#include "base/types.h"
#include "feed/feed_handler.h"
#include "journal/records.h"
#include "maker/hot_path.h"
#include "maker/message_budget.h"
#include "pricing/contracts.h"
#include "pricing/svi.h"
#include "pricing/vol_surface.h"
#include "sim/results.h"
#include "sim/sim_config.h"
#include "world/world_config.h"

namespace strikeline {

// One side of the market maker's quote in an option, as the exchange has it.
enum class QuoteState : std::uint8_t {
  kEmpty,
  kFresh,
  kStale,      // a trade with it would lose money
  kReplacing,  // a message that changes or deletes it is on its way
  kHit,        // a sniper has just traded with it
};

// What the viewer shows for one moment of a run.
struct ViewState {
  bool operator==(const ViewState&) const = default;

  struct Quote {
    bool operator==(const Quote&) const = default;
    Price price = {};
    QuoteState state = QuoteState::kEmpty;
  };
  struct Expiry {
    bool operator==(const Expiry&) const = default;
    // Of the last fit: its inputs, with k and the variance.
    std::vector<std::array<double, 2>> points;
    FitOutcome outcome = FitOutcome::kTooFewOptions;
    std::optional<SviCurve> curve;  // the last accepted one
  };
  struct Feed {
    bool operator==(const Feed&) const = default;
    FeedState state = FeedState::kWaiting;
    std::int64_t gaps = 0;
    // Packets that a line has brought first, line A and line B.
    std::array<std::int64_t, 2> first_arrivals{};
  };

  TimeNs time = 0;
  Price future = {};
  VolSurface surface;  // the hidden one
  MakerState maker = MakerState::kOffline;
  std::vector<std::array<Quote, 2>> quotes;  // by option - 1 and side
  std::vector<Expiry> expiries;
  std::uint32_t available = 0;  // messages
  std::array<Feed, 2> feeds;    // of the future and of the options
  MakerResults results;
};

// Whether the viewer can use a record: a file may hold any bytes. `previous` is
// the time of the record before it.
[[nodiscard]] bool IsUsable(const Record& record, const Contracts& contracts,
                            TimeNs previous);

// Follows the records of a run.
class RunObserver {
 public:
  explicit RunObserver(const SimConfig& config);

  // IsUsable() must accept the record.
  void OnRecord(const Record& record);
  // `now` is not before the last record.
  [[nodiscard]] ViewState StateAt(TimeNs now) const;

 private:
  // A request that the exchange has not handled yet.
  struct Request {
    std::uint32_t seq = 0;
    bool concerns_all = false;
    std::vector<std::size_t> sides;
  };
  struct FeedObserver {
    void Restart(std::uint64_t seq) {
      next_seq = seq;
      missing.clear();
    }

    ViewState::Feed shown;
    std::uint64_t next_seq = 0;       // 0: no packet yet
    std::set<std::uint64_t> missing;  // before it
  };

  static std::size_t IndexOf(InstrumentId option, Side side) {
    return 2 * (std::size_t{option} - 1) + strikeline::IndexOf(side);
  }
  FeedObserver& FeedOf(Product channel) {
    return feeds_[channel == Product::kFuture ? 0 : 1];
  }
  void OnPacket(const PacketReceived& packet);
  void OnRequestSent(const RequestSent& sent);

  WorldConfig world_;
  ResultsObserver results_;
  MessageBudget budget_;
  MakerState maker_ = MakerState::kOffline;
  std::vector<Request> requests_;
  std::vector<QuoteSent> entries_;  // of the next request
  std::vector<TimeNs> hits_;        // see IndexOf(); kNever: none
  std::vector<ViewState::Expiry> expiries_;
  std::array<FeedObserver, 2> feeds_;
};

// What the viewer shows for the whole run. All times ascend.
struct History {
  std::vector<TimeNs> moves;
  std::vector<TimeNs> gaps;       // in the future's feed
  std::vector<TimeNs> hits;       // trades of a sniper with the market maker
  std::vector<TimeNs> deletions;  // of all quotes
  // Each change of the number of available messages.
  struct Budget {
    TimeNs time = 0;
    std::uint32_t available = 0;
  };
  std::vector<Budget> budget;
};

class HistoryObserver {
 public:
  explicit HistoryObserver(const SimConfig& config);
  void OnRecord(const Record& record);
  [[nodiscard]] const History& history() const { return history_; }

 private:
  void AdvanceBudget(TimeNs now);

  WorldConfig world_;
  MessageBudget budget_;
  History history_;
};

// A run of which the viewer can show any moment. It may still grow.
class ViewedRun {
 public:
  explicit ViewedRun(SimConfig config);

  // Leaves out the record if no viewer can show it.
  void Add(const Record& record);
  // Every record is there, and the run has lasted as long as it should.
  void Finish() { is_finished_ = true; }
  [[nodiscard]] bool is_finished() const { return is_finished_; }
  // Going back means to start again from the first record.
  [[nodiscard]] ViewState StateAt(TimeNs time);

  [[nodiscard]] const SimConfig& config() const { return config_; }
  [[nodiscard]] const Contracts& contracts() const { return contracts_; }
  [[nodiscard]] const History& history() const { return history_.history(); }
  [[nodiscard]] TimeNs end() const {
    const TimeNs last = records_.empty() ? 0 : records_.back().time;
    return is_finished_ ? std::max(last, config_.world.duration) : last;
  }
  [[nodiscard]] std::int64_t left_out() const { return left_out_; }

 private:
  SimConfig config_;
  Contracts contracts_;
  std::vector<Record> records_;
  std::int64_t left_out_ = 0;
  bool is_finished_ = false;
  HistoryObserver history_;
  RunObserver observer_;
  std::size_t next_ = 0;  // the first record that observer_ does not know
};

}  // namespace strikeline

#endif  // STRIKELINE_VIEW_VIEW_STATE_H_
