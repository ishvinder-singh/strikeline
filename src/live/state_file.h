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
// and the fills and numbers of one participant. Entries are only ever appended,
// so a process that is killed loses at most the one that it is writing.
//
// It also loses the numbers of its last messages except those of fills, and the
// next process uses them again. The market maker compares only those of fills.
struct ExchangeState {
  std::uint16_t epoch = 0;  // 0: there was none
  Exchange::KeptState kept;
};

// Reads the bytes of a state file. An entry that is cut off is left out.
[[nodiscard]] ExchangeState ReadExchangeState(std::span<const std::byte> file);

class StateFile {
 public:
  // Continues the file, of which `state` is the content, and notes that the
  // next epoch begins. An empty path: nothing is written.
  StateFile(const std::string& path, const ExchangeState& state);

  // Appends the fills that are new since the last call, and the number of a new
  // session.
  void Save(const Exchange::KeptState& kept);
  // At the end of the process: appends the number of the last message.
  void SaveNumbers(const Exchange::KeptState& kept);

 private:
  FileDescriptor file_;
  std::size_t saved_fills_;
  std::uint32_t saved_session_;
};

}  // namespace strikeline

#endif  // STRIKELINE_LIVE_STATE_FILE_H_
