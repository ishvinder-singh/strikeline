#include "live/recorder.h"

#include <atomic>
#include <chrono>
#include <exception>
#include <span>
#include <string>
#include <string_view>
#include <thread>

#include "base/ring.h"
#include "journal/journal.h"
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

Recorder::Recorder(const Options& options, JournalRing& journal,
                   Ring<WireCell>* wire_log)
    : journal_(journal),
      wire_log_(wire_log),
      journal_file_(Begin(options.journal, JournalHeader::kMagic, options)),
      wire_log_file_(Begin(options.wire_log, kWireLogMagic, options)),
      thread_([this] { Run(); }) {}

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
      wire_log_file_ = {};
      continue;
    }
    if (is_last) return;
    if (!found) std::this_thread::sleep_for(std::chrono::microseconds{200});
  }
}

bool Recorder::WriteWhatIsThere() {
  const bool had_records = Move(journal_.ring(), journal_file_);
  const bool had_cells =
      wire_log_ != nullptr && Move(*wire_log_, wire_log_file_);
  return had_records || had_cells;
}

}  // namespace strikeline
