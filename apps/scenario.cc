#include "apps/scenario.h"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <fstream>
#include <ios>
#include <iterator>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "base/config.h"
#include "base/text.h"
#include "live/live_config.h"
#include "maker/maker_config.h"
#include "sim/faults.h"
#include "sim/sim_config.h"
#include "sim/simulator.h"
#include "world/script.h"

namespace strikeline {
namespace {

void Require(const std::string& place, const std::string& error) {
  if (!error.empty()) throw UserError(place + ": " + error);
}

// Reads the file, then the settings, and at last what the file names.
void Read(const std::string& path, const std::vector<std::string>& settings,
          Config& config, SimInput& input) {
  Require(path, config.Read(ReadFile(path)));
  for (const std::string& setting : settings) {
    const std::size_t dot = setting.find('.');
    if (dot == std::string::npos)
      throw UserError("a setting needs the form SECTION.KEY=VALUE: " + setting);
    Require("--set " + setting, config.Read("[" + setting.substr(0, dot) +
                                            "]\n" + setting.substr(dot + 1)));
  }
  const SimConfig& sim = input.config;
  Require(path, CheckSimConfig(sim));

  const auto read = [](const std::string& file, auto parse) {
    if (!file.empty()) Require(file, parse(ReadFile(file)));
  };
  read(sim.world.moves_file,
       [&](const std::string& text) { return ReadMoves(text, input.script); });
  read(sim.world.trades_file, [&](const std::string& text) {
    return ReadTrades(text, sim.world, input.script);
  });
  read(sim.faults_file,
       [&](const std::string& text) { return ReadFaults(text, input.faults); });
}

}  // namespace

int RunProgram(int argc, char** argv, int (*main)(std::span<char* const>)) {
  try {
    return main(std::span(argv, static_cast<std::size_t>(argc)).subspan(1));
  } catch (const std::exception& error) {
    std::fputs(error.what(), stderr);
    std::fputs("\n", stderr);
    return 2;
  }
}

std::string ReadFile(const std::string& path) {
  std::ifstream file(path, std::ios::binary);
  if (!file) throw UserError("cannot read " + path);
  return {std::istreambuf_iterator<char>(file), {}};
}

SimInput ReadScenario(const std::string& path,
                      const std::vector<std::string>& settings) {
  SimInput input;
  Config config;
  AddSimKeys(config, input.config);
  Read(path, settings, config, input);
  return input;
}

void AddDrawnFaults(SimInput& input) {
  const SimConfig& config = input.config;
  if (!config.faults_file.empty()) return;
  input.faults = DrawFaults(
      config.profile, static_cast<std::uint64_t>(config.world.seed),
      config.world.duration, VolSourceOf(config.maker) == VolSource::kFitted);
}

LiveInput ReadLiveScenario(const std::string& path,
                           const std::vector<std::string>& settings) {
  LiveInput input;
  Config config;
  AddSimKeys(config, input.scenario.config);
  AddLiveKeys(config, input.live);
  Read(path, settings, config, input.scenario);
  Require(path, CheckLiveConfig(input.live));
  return input;
}

std::string WriteConfig(LiveInput input) {
  Config config;
  AddSimKeys(config, input.scenario.config);
  AddLiveKeys(config, input.live);
  return config.Write();
}

LiveInput ReadConfig(std::string_view text) {
  LiveInput input;
  Config config;
  AddSimKeys(config, input.scenario.config);
  AddLiveKeys(config, input.live);
  Require("configuration", config.Read(text));
  Require("configuration", CheckSimConfig(input.scenario.config));
  return input;
}

SeedRange ReadSeeds(std::string_view text) {
  SeedRange seeds;
  const std::size_t dash = text.find('-');
  if (dash == std::string_view::npos ||
      !Parse(text.substr(0, dash), seeds.first).empty() ||
      !Parse(text.substr(dash + 1), seeds.last).empty() || seeds.first < 1 ||
      seeds.last < seeds.first) {
    throw UserError("the seeds must be a range like 1-100");
  }
  return seeds;
}

}  // namespace strikeline
