#ifndef STRIKELINE_APPS_SCENARIO_H_
#define STRIKELINE_APPS_SCENARIO_H_

#include <cstdint>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "live/live_config.h"
#include "sim/simulator.h"

namespace strikeline {

// Something that the user can correct.
class UserError : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};

// Runs `main` with the arguments after the program's name. Turns an exception
// into a message and the exit status 2.
int RunProgram(int argc, char** argv, int (*main)(std::span<char* const>));

// Reads a scenario file and the files that it names, whose paths are relative
// to the current directory. Each setting, like "world.seed=7", replaces a value
// of the file. Without a file of faults, AddDrawnFaults() must follow. Throws
// UserError.
[[nodiscard]] SimInput ReadScenario(const std::string& path,
                                    const std::vector<std::string>& settings);

// Draws the faults with the seed, unless the scenario names a file of them.
void AddDrawnFaults(SimInput& input);

// A scenario for the live programs also has the section [live].
struct LiveInput {
  SimInput scenario;
  LiveConfig live;
};
[[nodiscard]] LiveInput ReadLiveScenario(
    const std::string& path, const std::vector<std::string>& settings);
// The whole configuration as text, for the start of a journal, and back. Throws
// UserError.
[[nodiscard]] std::string WriteConfig(LiveInput input);
[[nodiscard]] LiveInput ReadConfig(std::string_view text);

// Reads a whole file. Throws UserError.
[[nodiscard]] std::string ReadFile(const std::string& path);

// Reads a range like "1-100". Throws UserError.
struct SeedRange {
  std::int64_t first = 0;
  std::int64_t last = 0;
};
[[nodiscard]] SeedRange ReadSeeds(std::string_view text);

}  // namespace strikeline

#endif  // STRIKELINE_APPS_SCENARIO_H_
