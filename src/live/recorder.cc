#include "live/recorder.h"

#include <atomic>
#include <chrono>
#include <exception>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "base/ring.h"
#include "journal/journal.h"
#include "journal/records.h"
#include "live/file.h"
#include "live/wire_log.h"

namespace strikeline {
namespace {

FileDescriptor Begin(const std::string& path, std::string_view magic,
                     const Recorder::Options& options) {
  if (path.empty()) return {};
  FileDescriptor file = OpenForWriting(path, OpenMode::kReplace);
  WriteAll(file, MakeFileStart(magic, options.program, options.seed,
                               options.commit, options.config));
  return file;
}

template <class T>
bool Move(Ring<T>& ring, const FileDescriptor& file) {
  const std::span<const T> items = ring.Front();
  if (items.empty()) return false;
  if (file.is_open()) WriteAll(file, std::as_bytes(items));
  ring.Pop(items.size());
  return true;
}

}  // namespace

Recorder::Recorder(const Options& options, std::vector<JournalRing*> journals)
    : journals_(std::move(journals)),
      journal_file_(Begin(options.journal, JournalHeader::kMagic, options)) {
  for (const WireLogFile& log : options.wire_logs) {
    wire_logs_.push_back(
        {.file = Begin(log.path, kWireLogMagic, options), .ring = log.ring});
  }
  thread_ = std::thread([this] { Run(); });
}

Recorder::~Recorder() {
  is_finishing_.store(true, std::memory_order_release);
  if (thread_.joinable()) thread_.join();
}

void Recorder::Finish() {
  // Pairs with the acquire in Run: it sees all that is in the rings now.
  is_finishing_.store(true, std::memory_order_release);
  if (thread_.joinable()) thread_.join();
  if (error_) std::rethrow_exception(error_);
}

void Recorder::Run() {
  while (true) {
    // Asked first, so that nothing can arrive between a last look into the
    // rings and the answer.
    const bool is_last = is_finishing_.load(std::memory_order_acquire);
    bool found = false;
    try {
      while (WriteWhatIsThere()) found = true;
    } catch (...) {
      // Without the files, the rings still empty. A full one would let the
      // other thread wait for ever.
      error_ = std::current_exception();
      journal_file_ = {};
      for (OpenWireLog& log : wire_logs_) log.file = {};
      continue;
    }
    if (is_last) return;
    if (!found) std::this_thread::sleep_for(std::chrono::microseconds{200});
  }
}

bool Recorder::WriteWhatIsThere() {
  bool found = false;
  for (const OpenWireLog& log : wire_logs_)
    if (Move(*log.ring, log.file)) found = true;
  // Looked at before the other rings are emptied, and written after them. So
  // whatever the others hold when the last record is written comes before it.
  Ring<Record>& first = journals_[0]->ring();
  const std::span<const Record> records = first.Front();
  for (JournalRing* const other : std::span(journals_).subspan(1))
    while (Move(other->ring(), journal_file_)) found = true;
  if (records.empty()) return found;
  if (journal_file_.is_open()) WriteAll(journal_file_, std::as_bytes(records));
  first.Pop(records.size());
  return true;
}

}  // namespace strikeline
