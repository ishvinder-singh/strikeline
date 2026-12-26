#ifndef STRIKELINE_APPS_JOURNAL_FILES_H_
#define STRIKELINE_APPS_JOURNAL_FILES_H_

#include <cstdint>
#include <fstream>
#include <ios>
#include <memory>
#include <string>
#include <vector>

#include "base/time.h"
#include "journal/journal.h"
#include "journal/records.h"
#include "sim/sim_config.h"
#include "view/live_merge.h"
#include "view/view_state.h"

namespace strikeline {

// A journal that may still grow.
class JournalFile {
 public:
  // The file must hold the header and the configuration. Throws UserError.
  explicit JournalFile(const std::string& path);

  // Reads the next record, if all of it is there. Throws UserError if the file
  // has become shorter, because the program has started again.
  bool Read(Record& record);

  [[nodiscard]] Program program() const { return program_; }
  [[nodiscard]] const SimConfig& config() const { return config_; }

 private:
  std::string path_;
  std::ifstream file_;
  std::streamoff next_ = 0;  // where the next record begins
  Program program_{};
  SimConfig config_;
};

// The run in one journal of a simulation, or in the two of a live run, which
// may still go on.
class JournalFiles {
 public:
  // Throws UserError.
  explicit JournalFiles(const std::vector<std::string>& paths);

  // Adds to the run what the files have got since the last time. `now` is of
  // any steady clock. After 2 s without a new record, a live run counts as
  // ended. The journal of a simulation is read once, because it does not grow.
  void Update(TimeNs now);

  [[nodiscard]] ViewedRun& run() { return *run_; }
  [[nodiscard]] bool is_live() const { return files_.size() == 2; }
  // Records that no viewer can show.
  [[nodiscard]] std::int64_t left_out() const {
    return left_out_ + run_->left_out();
  }

 private:
  std::vector<JournalFile> files_;  // the world's first
  LiveMerge merge_;
  TimeNs last_growth_ = 0;
  std::int64_t left_out_ = 0;
  std::unique_ptr<ViewedRun> run_;
};

}  // namespace strikeline

#endif  // STRIKELINE_APPS_JOURNAL_FILES_H_
