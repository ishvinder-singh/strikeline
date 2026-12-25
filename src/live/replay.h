#ifndef STRIKELINE_LIVE_REPLAY_H_
#define STRIKELINE_LIVE_REPLAY_H_

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>

#include "maker/maker_config.h"
#include "pricing/contracts.h"
#include "pricing/vol_surface.h"

namespace strikeline {

struct ReplayResult {
  std::int64_t events = 0;    // that the hot path was given
  std::int64_t messages = 0;  // that it sent both times
  // The first difference, or what is wrong with the log. Empty if the new hot
  // path has sent the same bytes at the same times.
  std::string error;
};

// Gives the input in a wire log to a new hot path and compares what it sends.
// `entries` is the log without its start. The rest must be what the logged hot
// path was made with.
[[nodiscard]] ReplayResult Replay(std::span<const std::byte> entries,
                                  const MakerConfig& config,
                                  const ExchangeRules& rules,
                                  const Contracts& contracts,
                                  const VolSurface& surface);

}  // namespace strikeline

#endif  // STRIKELINE_LIVE_REPLAY_H_
