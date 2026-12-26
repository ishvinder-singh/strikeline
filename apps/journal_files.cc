#include "apps/journal_files.h"

#include <algorithm>
#include <cstddef>
#include <ios>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "apps/scenario.h"
#include "base/time.h"
#include "journal/journal.h"
#include "journal/records.h"
#include "sim/sim_config.h"
#include "view/view_state.h"

namespace strikeline {

JournalFile::JournalFile(const std::string& path)
    : path_(path), file_(path, std::ios::binary) {
  if (!file_) throw UserError("cannot read " + path);
  // Only the beginning, because the file can be larger than the memory.
  JournalHeader header;
  file_.read(reinterpret_cast<char*>(&header), sizeof(header));
  file_.clear();
  file_.seekg(0, std::ios::end);
  const std::streamoff size =
      std::min(std::streamoff{file_.tellg()},
               static_cast<std::streamoff>(sizeof(header)) +
                   std::streamoff{header.config_length});
  std::string bytes(static_cast<std::size_t>(size), '\0');
  file_.seekg(0);
  file_.read(bytes.data(), static_cast<std::streamsize>(size));
  const auto journal = JournalReader::Open(std::as_bytes(std::span(bytes)));
  if (!journal) throw UserError(path + " is not a journal");
  program_ = journal->header().program;
  config_ = ReadConfig(journal->config()).scenario.config;
  next_ = static_cast<std::streamoff>(sizeof(JournalHeader) +
                                      journal->config().size());
  file_.seekg(next_);
}

bool JournalFile::Read(Record& record) {
  if (file_.read(reinterpret_cast<char*>(&record), sizeof(record))) {
    next_ += static_cast<std::streamoff>(sizeof(record));
    return true;
  }
  file_.clear();
  file_.seekg(0, std::ios::end);
  if (file_.tellg() < next_) throw UserError(path_ + " was written anew");
  file_.seekg(next_);
  return false;
}

JournalFiles::JournalFiles(const std::vector<std::string>& paths) {
  for (const std::string& path : paths) files_.emplace_back(path);
  if (files_.size() == 2 && files_[0].program() == Program::kLiveMaker)
    std::swap(files_[0], files_[1]);
  const bool is_simulation =
      files_.size() == 1 && files_[0].program() == Program::kSim;
  const bool is_live = files_.size() == 2 &&
                       files_[0].program() == Program::kLiveWorld &&
                       files_[1].program() == Program::kLiveMaker;
  if (!is_simulation && !is_live) {
    throw UserError(
        "give the journal of a simulation, or those of sl_world and sl_maker");
  }
  SimConfig config = files_[0].config();
  config.maker = files_.back().config().maker;
  run_ = std::make_unique<ViewedRun>(std::move(config));
}

void JournalFiles::Update(TimeNs now) {
  constexpr TimeNs kLongestPause = 2 * kSecond;
  Record record;
  if (run_->is_finished()) return;
  if (!is_live()) {
    while (files_[0].Read(record)) {
      if (record.time > run_->config().world.duration) {
        ++left_out_;
      } else {
        run_->Add(record);
      }
    }
    run_->Finish();
    return;
  }
  const auto is_usable = [&] {
    last_growth_ = now;
    const bool usable = IsUsable(record, run_->contracts(), 0);
    if (!usable) ++left_out_;
    return usable;
  };
  while (files_[0].Read(record))
    if (is_usable()) merge_.AddWorld(record);
  while (files_[1].Read(record))
    if (is_usable()) merge_.AddMaker(record);
  for (const Record& next : merge_.Take(now - last_growth_ > kLongestPause))
    run_->Add(next);
}

}  // namespace strikeline
