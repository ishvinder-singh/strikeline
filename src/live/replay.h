#ifndef STRIKELINE_LIVE_REPLAY_H_
#define STRIKELINE_LIVE_REPLAY_H_

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>

#include "maker/maker_config.h"
#include "pricing/contracts.h"

namespace strikeline {

struct ReplayResult {
  std::int64_t events = 0;    // that the path was given
  std::int64_t messages = 0;  // or surfaces, that it sent both times
  // The first difference, or what is wrong with the log. Empty if the new path
  // has sent the same at the same times.
  std::string error;
};

// Gives the input in a wire log to a new hot path or fit path and compares what
// it sends. `entries` is the log without its start. The rest must be what the
// logged path was made with.
[[nodiscard]] ReplayResult ReplayHotPath(std::span<const std::byte> entries,
                                         const MakerConfig& config,
                                         const ExchangeRules& rules,
                                         const Contracts& contracts);
[[nodiscard]] ReplayResult ReplayFitPath(std::span<const std::byte> entries,
                                         const MakerConfig& config,
                                         const ExchangeRules& rules,
                                         const Contracts& contracts);

}  // namespace strikeline

#endif  // STRIKELINE_LIVE_REPLAY_H_
