// Runs a scenario in simulated time, once or with many seeds.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <fstream>
#include <iostream>
#include <map>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "apps/scenario.h"
#include "commit.h"
#include "journal/journal.h"
#include "journal/records.h"
#include "sim/faults.h"
#include "sim/invariants.h"
#include "sim/maker_client.h"
#include "sim/results.h"
#include "sim/sim_config.h"
#include "sim/simulator.h"
#include "tests/reference/reference_oracle.h"
#include "world/world_config.h"

namespace strikeline {
namespace {

constexpr std::string_view kUsage =
    R"(sl_sim SCENARIO [--set SECTION.KEY=VALUE]... [--seeds FIRST-LAST] [--draw]
       [--shrink] [--results]

  --set     replaces a value of the scenario file
  --seeds   runs the scenario once with each of these seeds
  --draw    each seed also draws the policy, the limits, the delays and, instead
            of a fitted volatility, whether the market maker knows it
  --shrink  if a run fails, looks for the faults that it needs to fail
  --results prints one line of JSON per run: the seed, the hash of the journal
            and how the market maker did. The books are not compared with those
            of the second exchange.

Paths are relative to the current directory. The exit status is 1 if a run
violates an invariant and 2 if it cannot start.
)";

struct Options {
  std::string scenario;
  std::vector<std::string> settings;
  std::optional<SeedRange> seeds;  // instead of the seed of the scenario
  bool draw = false;
  bool shrink = false;
  bool results = false;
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
      options.seeds = ReadSeeds(value());
    } else if (argument == "--draw") {
      options.draw = true;
    } else if (argument == "--shrink") {
      options.shrink = true;
    } else if (argument == "--results") {
      options.results = true;
    } else if (argument.starts_with("--") || !options.scenario.empty()) {
      throw UserError(std::string(kUsage));
    } else {
      options.scenario = argument;
    }
  }
  if (options.scenario.empty()) throw UserError(std::string(kUsage));
  return options;
}

// A finished run.
class Run {
 public:
  // Comparing the books with those of the second exchange takes time.
  Run(const SimInput& input, bool compares_books)
      : client_(input.config),
        oracle_(MakeExchangeConfig(input.config.world)),
        simulator_(input, client_, compares_books ? &oracle_ : nullptr) {
    simulator_.Run();
  }

  [[nodiscard]] const Simulator& simulator() const { return simulator_; }
  [[nodiscard]] std::string violated() const {
    const auto& violation = simulator_.violation();
    return violation ? violation->invariant : "";
  }

 private:
  MakerClient client_;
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
        return Run(shorter, true).violated() == violated;
      });
  std::cout << "  " << needed.size() << " of " << input.faults.size()
            << " faults are needed:\n";
  for (const Fault& fault : needed)
    std::cout << "    " << Describe(fault) << "\n";
}

void WriteJournal(const std::string& path, std::span<const std::byte> bytes) {
  if (path.empty()) return;
  std::ofstream file(path, std::ios::binary);
  file.write(reinterpret_cast<const char*>(bytes.data()),
             static_cast<std::streamsize>(bytes.size()));
  if (!file.flush()) throw UserError("cannot write " + path);
}

// These return whether every invariant held.

bool PrintResults(const SimInput& input) {
  const Run run(input, false);
  const std::span<const std::byte> bytes = run.simulator().journal();
  const auto journal = JournalReader::Open(bytes);
  if (!journal) throw std::logic_error("the journal of the run is damaged");
  std::cout << R"({"seed": )" << input.config.world.seed << R"(, "hash": ")"
            << HashJournal(bytes) << R"(", "violated": ")" << run.violated()
            << R"(", "results": )"
            << ToJson(ComputeResults(input.config, *journal)) << "}\n";
  WriteJournal(input.config.journal, bytes);
  return run.violated().empty();
}

bool RunOnce(const SimInput& input, bool shrink, bool summary) {
  // First, so that a crash names its seed too.
  std::cout << "seed " << input.config.world.seed << ": " << std::flush;
  const Run run(input, true);
  const auto& violation = run.simulator().violation();
  const std::span<const std::byte> bytes = run.simulator().journal();
  const auto journal = JournalReader::Open(bytes);
  if (!journal) throw std::logic_error("the journal of the run is damaged");
  std::cout << (violation ? "FAILED" : "good") << ", " << input.faults.size()
            << " faults, " << journal->size() << " records, "
            << run.simulator().invariants().digests_checked()
            << " client books checked, hash " << HashJournal(bytes) << "\n";
  if (summary) PrintSummary(*journal);
  WriteJournal(input.config.journal, bytes);
  if (!violation) return true;
  PrintViolation(*violation, *journal);
  if (shrink) PrintShorterList(input, violation->invariant);
  return false;
}

int Main(std::span<char* const> arguments) {
  const Options options = ReadOptions(arguments);
  SimInput scenario = ReadScenario(options.scenario, options.settings);
  scenario.commit = kCommit;
  const std::int64_t own_seed = scenario.config.world.seed;
  const auto [first, last] =
      options.seeds.value_or(SeedRange{.first = own_seed, .last = own_seed});
  if (!scenario.config.journal.empty() && first != last)
    throw UserError("a journal can hold only one run");
  int failed = 0;
  for (std::int64_t seed = first; seed <= last; ++seed) {
    SimInput input = scenario;
    input.config.world.seed = seed;
    if (options.draw)
      DrawSettings(static_cast<std::uint64_t>(seed), input.config);
    if (input.config.faults_file.empty()) {
      input.faults =
          DrawFaults(input.config.profile, static_cast<std::uint64_t>(seed),
                     input.config.world.duration,
                     input.config.maker.vol_source == "fitted");
    }
    const bool is_good = options.results
                             ? PrintResults(input)
                             : RunOnce(input, options.shrink, first == last);
    if (!is_good) ++failed;
  }
  if (first < last && !options.results) {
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
