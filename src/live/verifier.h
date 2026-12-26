#ifndef STRIKELINE_LIVE_VERIFIER_H_
#define STRIKELINE_LIVE_VERIFIER_H_

#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "base/time.h"
#include "base/types.h"
#include "journal/journal.h"
#include "journal/records.h"
#include "maker/path_messages.h"
#include "protocol/feed_messages.h"
#include "world/world_config.h"

namespace strikeline {

// Checks the files of a live run against each other, after it has ended:
//
//   complete      no record is missing, except at the end of a killed process
//   audits        the market maker's book of the future had the same digest as
//                 the exchange's snapshots
//   fills         the market maker knew all its fills, and its positions
//   max_position  no option position at the exchange exceeded the limit
//   message       the market maker sent no quote that makes no sense, and the
//                 exchange rejected none of its messages as wrong
//   delete_all    no quote rested between a deletion of all and the next quote
//   trades        the future's feed showed the trades of the exchange's
//                 journal, and nobody traded with themselves
//   limit         nobody had more messages accepted than allowed, apart from
//                 heartbeats, which are free
//   kill_switch   it acted only for the operator
//   feed          the hot path logged each packet of the future's feed that its
//                 receiver gave it, and with AF_XDP, the receiver knows what
//                 became of each packet that the filter in the kernel saw
//   own_orders    the fit path was not told of orders of others as if they were
//                 the market maker's, if there was always room to tell it
class Verifier {
 public:
  Verifier(const WorldConfig& world, std::int64_t max_position);

  // The journals and the wire logs of each program, in the order of its
  // processes.
  void AddWorldJournal(const JournalReader& journal);
  void AddMakerJournal(const JournalReader& journal);
  // The entries of a hot path's or a fit path's log, without its start.
  void AddWireLog(std::span<const std::byte> entries);
  void AddFitLog(std::span<const std::byte> entries);
  // Compares them. Call it last.
  void Finish();

  // Like "fills: ...", at most a few for each kind.
  [[nodiscard]] const std::vector<std::string>& errors() const {
    return errors_;
  }

  // What has happened, so that a test can see that the run was not empty.
  struct Counts {
    std::int64_t trades = 0;  // of the market maker's quotes
    std::int64_t hedges = 0;  // that traded
    std::int64_t mass_quotes = 0;
    std::int64_t throttled = 0;  // rejections of its messages
    std::int64_t audits = 0;
    std::int64_t gaps = 0;
    std::int64_t gaps_closed_by_snapshot = 0;
    std::int64_t packets = 0;         // different ones of the future's feed
    std::int64_t only_on_line_b = 0;  // of these
    std::int64_t bypassed = 0;  // packets that hot paths got through AF_XDP
    std::int64_t logons = 0;
    std::int64_t epochs = 0;
    std::int64_t killed_processes = 0;
    std::int64_t packets_dropped = 0;  // by the kernel
    std::int64_t fits = 0;
    std::int64_t accepted_fits = 0;
    std::int64_t doubtful_fits = 0;  // see FitPath
    // That the hot path has told the fit path of.
    std::int64_t own_orders = 0;
  };
  [[nodiscard]] const Counts& counts() const { return counts_; }

 private:
  struct Position {
    InstrumentId instrument = 0;
    std::int64_t value = 0;
  };

  void CheckCompleteness(const JournalReader& journal, const std::string& name);
  void OnRequest(TimeNs now, const RequestHandled& request);
  void OnMatch(TimeNs now, const MatchMade& match);
  void OnQuoteChange(TimeNs now, const QuoteChange& change);
  [[nodiscard]] bool AreQuotes(const OwnOrders& orders) const;
  void OnQuoteSent(TimeNs now, const QuoteSent& quote);
  void CheckFeed();
  void Fail(const std::string& kind, TimeNs now, const std::string& what);

  std::int64_t max_position_;
  TimeNs throttle_window_;
  std::vector<std::size_t> limits_;  // of each participant, 0: none
  std::vector<std::string> errors_;
  std::map<std::string, int> error_counts_;
  Counts counts_;

  // The world
  std::map<TradeId, MatchMade> matches_;
  std::map<InstrumentId, std::int64_t> positions_;
  std::vector<Position> fills_;  // of the market maker: its position after each
  std::vector<std::deque<TimeNs>> accepted_;  // requests of each participant
  bool all_deleted_ = false;
  std::vector<OwnOrders> quotes_;  // the IDs of all its quotes, ascending
  // The market maker
  struct ReportedFill {
    TimeNs time = 0;
    std::uint32_t seq = 0;
    Position position;
  };
  std::vector<ReportedFill> reported_fills_;
  // For each process. Nothing if it was killed.
  std::vector<std::optional<FeedReceived>> received_;
  std::vector<std::uint64_t> logged_packets_;
  std::set<std::uint32_t> fill_numbers_;
  using BookVersion = std::pair<std::uint32_t, std::uint64_t>;  // epoch, packet
  struct AuditedBook {
    TimeNs time = 0;
    BookVersion version;
    std::uint64_t digest = 0;
  };
  std::vector<AuditedBook> audits_;
  // The feed
  std::map<BookVersion, std::uint64_t> snapshots_;  // their digests
  std::map<TradeId, OrderExecute> trades_;
};

}  // namespace strikeline

#endif  // STRIKELINE_LIVE_VERIFIER_H_
