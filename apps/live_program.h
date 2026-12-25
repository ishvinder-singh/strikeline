#ifndef STRIKELINE_APPS_LIVE_PROGRAM_H_
#define STRIKELINE_APPS_LIVE_PROGRAM_H_

#include <atomic>
#include <cstddef>
#include <span>

#include "apps/scenario.h"
#include "journal/journal.h"
#include "live/recorder.h"

// What the live programs have in common.
namespace strikeline {

inline constexpr std::size_t kJournalRingSize = std::size_t{1} << 18;

// Reads "SCENARIO [--set SECTION.KEY=VALUE]...". Throws UserError with `usage`.
[[nodiscard]] LiveInput ReadLiveArguments(std::span<char* const> arguments,
                                          const char* usage);

// Becomes true when the process gets SIGINT or SIGTERM. Call it before any
// other thread starts.
[[nodiscard]] const std::atomic<bool>& StopOnSignals();

// Runs `main` and turns an exception into a message and the exit status 2.
int RunProgram(int argc, char** argv, int (*main)(std::span<char* const>));

}  // namespace strikeline

#endif  // STRIKELINE_APPS_LIVE_PROGRAM_H_
