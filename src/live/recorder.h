#ifndef STRIKELINE_LIVE_RECORDER_H_
#define STRIKELINE_LIVE_RECORDER_H_

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "base/ring.h"
#include "journal/journal.h"
#include "journal/records.h"
#include "live/file.h"
#include "live/wire_log.h"

namespace strikeline {

// The journal of one thread. It never waits: a record that finds no room is
// lost, and leaves a hole in the numbers.
class JournalRing {
 public:
  explicit JournalRing(std::size_t capacity) : ring_(capacity) {}

  void Write(Record record) {
    record.number = ++counts_[static_cast<std::size_t>(record.actor) - 1];
    if (!ring_.TryPush(record)) ++dropped_;
  }
  // Waits until there is room.
  void WriteLast(Record record) {
    record.number = ++counts_[static_cast<std::size_t>(record.actor) - 1];
    while (!ring_.TryPush(record)) std::this_thread::yield();
  }
  [[nodiscard]] std::uint64_t dropped() const { return dropped_; }
  // For the thread that writes the file.
  [[nodiscard]] Ring<Record>& ring() { return ring_; }

 private:
  Ring<Record> ring_;
  std::array<std::uint32_t, kActorCount> counts_{};
  std::uint64_t dropped_ = 0;
};

// Moves records and wire log entries from their rings to files, in a thread of
// its own.
class Recorder {
 public:
  // Where to write, and how each file begins. An empty path: nothing is
  // written, but the rings are emptied all the same.
  struct WireLogFile {
    std::string path;
    Ring<WireCell>* ring = nullptr;  // not null
  };
  struct Options {
    std::string journal;
    std::vector<WireLogFile> wire_logs;
    Program program{};
    std::uint64_t seed = 0;
    std::string_view commit;
    std::string_view config;
  };

  // Opens the files and starts the thread. All journals go to the same file,
  // and the last record of the first one comes last if the threads of the
  // others have ended before it. Throws std::system_error.
  Recorder(const Options& options, std::vector<JournalRing*> journals);
  Recorder(const Recorder&) = delete;
  Recorder& operator=(const Recorder&) = delete;
  ~Recorder();

  // Writes the rest and ends the thread. Nobody may write into the rings any
  // more. Throws what has gone wrong in the thread.
  void Finish();

 private:
  struct OpenWireLog {
    FileDescriptor file;
    Ring<WireCell>* ring;
  };

  void Run();
  // Returns whether there was anything.
  bool WriteWhatIsThere();

  std::vector<JournalRing*> journals_;
  std::vector<OpenWireLog> wire_logs_;
  FileDescriptor journal_file_;
  std::atomic<bool> is_finishing_ = false;
  std::exception_ptr error_;  // read after the thread has ended
  std::thread thread_;
};

}  // namespace strikeline

#endif  // STRIKELINE_LIVE_RECORDER_H_
