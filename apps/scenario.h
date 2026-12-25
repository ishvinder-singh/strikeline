#ifndef STRIKELINE_APPS_SCENARIO_H_
#define STRIKELINE_APPS_SCENARIO_H_

#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "sim/simulator.h"

namespace strikeline {

// Something that the user can correct.
class UserError : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};

// Reads a scenario file and the files that it names, whose paths are relative
// to the current directory. Each setting, like "world.seed=7", replaces a value
// of the file. Without a file of faults, the caller must draw them. Throws
// UserError.
[[nodiscard]] SimInput ReadScenario(const std::string& path,
                                    const std::vector<std::string>& settings);

// Reads a range like "1-100". Throws UserError.
struct SeedRange {
  std::int64_t first = 0;
  std::int64_t last = 0;
};
[[nodiscard]] SeedRange ReadSeeds(std::string_view text);

}  // namespace strikeline

#endif  // STRIKELINE_APPS_SCENARIO_H_
