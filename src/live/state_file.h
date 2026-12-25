#ifndef STRIKELINE_LIVE_STATE_FILE_H_
#define STRIKELINE_LIVE_STATE_FILE_H_

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>

#include "exchange/exchange.h"
#include "live/file.h"

namespace strikeline {

// What the exchange keeps when its process ends: the number of the last epoch,
// and the fills and message numbers of one participant. Entries are only ever
// appended, so the file is good also after a process that was killed. Such a
// process loses the numbers of its last messages except those of fills, and the
// next one uses them again. Only fills are ever sent again.
struct ExchangeState {
  std::uint16_t epoch = 0;  // 0: there was none
  Exchange::KeptState kept;
};

// Reads the bytes of a state file. An entry that is cut off is left out.
[[nodiscard]] ExchangeState ReadExchangeState(std::span<const std::byte> file);

class StateFile {
 public:
  // Notes that a new epoch begins. An empty path: nothing is written.
  StateFile(const std::string& path, std::uint16_t epoch);

  // Appends the fills that are new since the last call.
  void SaveFills(const Exchange::KeptState& kept);
  // Also notes the numbers.
  void Save(const Exchange::KeptState& kept);
  // Those are in the file already.
  void SkipFills(std::size_t count) { saved_fills_ = count; }

 private:
  FileDescriptor file_;
  std::size_t saved_fills_ = 0;
};

}  // namespace strikeline

#endif  // STRIKELINE_LIVE_STATE_FILE_H_
