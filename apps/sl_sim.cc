// Runs a scenario in simulated time, once or with many seeds.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "base/config.h"
#include "base/text.h"
#include "commit.h"
#include "journal/journal.h"
#include "journal/records.h"
#include "sim/faults.h"
#include "sim/feed_listener.h"
#include "sim/invariants.h"
#include "sim/sim_config.h"
#include "sim/simulator.h"
#include "tests/reference/reference_oracle.h"
#include "world/script.h"
#include "world/world_config.h"

namespace strikeline {
namespace {

constexpr std::string_view kUsage =
    R"(sl_sim SCENARIO [--set SECTION.KEY=VALUE]... [--seeds FIRST-LAST] [--shrink]

  --set     replaces a value of the scenario file
  --seeds   runs the scenario once with each of these seeds
  --shrink  if a run fails, looks for the faults that it needs to fail

Paths are relative to the current directory. The exit status is 1 if a run
violates an invariant and 2 if it cannot start.
)";

// Something that the user can correct.
class UserError : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};

struct Options {
  std::string scenario;
  std::vector<std::string> settings;
  std::int64_t first_seed = 0;  // 0: the seed of the scenario
  std::int64_t last_seed = 0;
  bool shrink = false;
};

Options ReadOptions(std::span<char* const> arguments) {
  Options options;
  for (std::size_t i = 0; i < arguments.size(); ++i) {
    const std::string_view argument = arguments[i];
    const auto value = [&]() -> std::string_view {
      if (++i == arguments.size())
        throw UserError(std::string(argument) + " needs a value");
      return arguments[i];
    };
    if (argument == "--set") {
      options.settings.emplace_back(value());
    } else if (argument == "--seeds") {
      const std::string_view range = value();
      const std::size_t dash = range.find('-');
      if (dash == std::string_view::npos ||
          !Parse(range.substr(0, dash), options.first_seed).empty() ||
          !Parse(range.substr(dash + 1), options.last_seed).empty() ||
          options.first_seed < 1 || options.last_seed < options.first_seed) {
        throw UserError("--seeds needs a range like 1-100");
      }
    } else if (argument == "--shrink") {
      options.shrink = true;
    } else if (argument.starts_with("--") || !options.scenario.empty()) {
      throw UserError(std::string(kUsage));
    } else {
      options.scenario = argument;
    }
  }
  if (options.scenario.empty()) throw UserError(std::string(kUsage));
  return options;
}

std::string ReadFile(const std::string& path) {
  std::ifstream file(path, std::ios::binary);
  if (!file) throw UserError("cannot read " + path);
  return {std::istreambuf_iterator<char>(file), {}};
}

void Require(const std::string& place, const std::string& error) {
  if (!error.empty()) throw UserError(place + ": " + error);
}

SimInput ReadInput(const Options& options) {
  SimInput input;
  input.commit = kCommit;
  SimConfig& sim = input.config;
  Config config;
  AddSimKeys(config, sim);
  Require(options.scenario, config.Read(ReadFile(options.scenario)));
  for (const std::string& setting : options.settings) {
    const std::size_t dot = setting.find('.');
    if (dot == std::string::npos)
      throw UserError("--set needs SECTION.KEY=VALUE, not " + setting);
    Require("--set " + setting, config.Read("[" + setting.substr(0, dot) +
                                            "]\n" + setting.substr(dot + 1)));
  }
  Require(options.scenario, CheckWorldConfig(sim.world));
  const auto read = [](const std::string& path, auto parse) {
    if (!path.empty()) Require(path, parse(ReadFile(path)));
  };
  read(sim.world.moves_file,
       [&](const std::string& text) { return ReadMoves(text, input.script); });
  read(sim.world.trades_file, [&](const std::string& text) {
    return ReadTrades(text, sim.world, input.script);
  });
  read(sim.faults_file,
       [&](const std::string& text) { return ReadFaults(text, input.faults); });
  if (!sim.journal.empty() && options.first_seed != options.last_seed)
    throw UserError("a journal can hold only one run");
  return input;
}

// A finished run.
class Run {
 public:
  explicit Run(const SimInput& input)
      : client_(input.config),
        oracle_(MakeExchangeConfig(input.config.world)),
        simulator_(input, client_, &oracle_) {
    simulator_.Run();
  }

  [[nodiscard]] const Simulator& simulator() const { return simulator_; }
  [[nodiscard]] std::string violated() const {
    const auto& violation = simulator_.violation();
    return violation ? violation->invariant : "";
  }

 private:
  FeedListener client_;
  ReferenceOracle oracle_;
  Simulator simulator_;
};

void PrintViolation(const Violation& violation, const JournalReader& journal) {
  constexpr std::size_t kLastRecords = 50;
  std::cout << "  " << violation.invariant << " violated at " << violation.time
            << " ns: " << violation.what << "\n";
  const std::size_t size = journal.size();
  for (std::size_t i = size - std::min(size, kLastRecords); i < size; ++i)
    std::cout << "  " << Describe(journal[i]) << "\n";
}

void PrintSummary(const JournalReader& journal) {
  std::map<std::string_view, std::int64_t> counts;
  for (std::size_t i = 0; i < journal.size(); ++i)
    ++counts[NameOf(journal[i].type)];
  for (const auto& [name, count] : counts)
    std::cout << "  " << name << " " << count << "\n";
}

void PrintShorterList(const SimInput& input, const std::string& violated) {
  const std::vector<Fault> needed =
      ShrinkFaults(input.faults, [&](const std::vector<Fault>& faults) {
        SimInput shorter = input;
        shorter.faults = faults;
        return Run(shorter).violated() == violated;
      });
  std::cout << "  " << needed.size() << " of " << input.faults.size()
            << " faults are needed:\n";
  for (const Fault& fault : needed)
    std::cout << "    " << Describe(fault) << "\n";
}

// Returns whether every invariant held.
bool RunOnce(const SimInput& input, bool shrink, bool summary) {
  // First, so that a crash names its seed too.
  std::cout << "seed " << input.config.world.seed << ": " << std::flush;
  const Run run(input);
  const auto& violation = run.simulator().violation();
  const std::span<const std::byte> bytes = run.simulator().journal();
  const auto journal = JournalReader::Open(bytes);
  if (!journal) throw std::logic_error("the journal of the run is damaged");
  std::cout << (violation ? "FAILED" : "good") << ", " << input.faults.size()
            << " faults, " << journal->size() << " records, "
            << run.simulator().invariants().digests_checked()
            << " client books checked, hash " << HashJournal(bytes) << "\n";
  if (summary) PrintSummary(*journal);
  if (const std::string& path = input.config.journal; !path.empty()) {
    std::ofstream file(path, std::ios::binary);
    file.write(reinterpret_cast<const char*>(bytes.data()),
               static_cast<std::streamsize>(bytes.size()));
    if (!file.flush()) throw UserError("cannot write " + path);
  }
  if (!violation) return true;
  PrintViolation(*violation, *journal);
  if (shrink) PrintShorterList(input, violation->invariant);
  return false;
}

int Main(std::span<char* const> arguments) {
  const Options options = ReadOptions(arguments);
  SimInput input = ReadInput(options);
  std::int64_t first = options.first_seed;
  std::int64_t last = options.last_seed;
  if (first == 0) first = last = input.config.world.seed;
  int failed = 0;
  for (std::int64_t seed = first; seed <= last; ++seed) {
    input.config.world.seed = seed;
    if (input.config.faults_file.empty()) {
      input.faults =
          DrawFaults(input.config.profile, static_cast<std::uint64_t>(seed),
                     input.config.world.duration);
    }
    if (!RunOnce(input, options.shrink, first == last)) ++failed;
  }
  if (first < last) {
    std::cout << failed << " of " << last - first + 1 << " runs failed\n";
  }
  return failed == 0 ? 0 : 1;
}

}  // namespace
}  // namespace strikeline

int main(int argc, char** argv) {
  try {
    return strikeline::Main(
        std::span(argv, static_cast<std::size_t>(argc)).subspan(1));
  } catch (const std::exception& error) {
    std::fputs(error.what(), stderr);
    std::fputs("\n", stderr);
    return 2;
  }
}
