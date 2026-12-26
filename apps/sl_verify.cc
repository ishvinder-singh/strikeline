// Checks the files of a live run against each other, and gives the market
// maker's input to a new one.

#include <cstddef>
#include <cstdint>
#include <exception>
#include <iostream>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "apps/scenario.h"
#include "journal/journal.h"
#include "live/file.h"
#include "live/replay.h"
#include "live/verifier.h"
#include "live/wire_log.h"
#include "sim/sim_config.h"
#include "world/world_config.h"

namespace strikeline {
namespace {

constexpr const char* kUsage =
    R"(sl_verify --world JOURNAL... --maker JOURNAL... --wire-log LOG... [--fit-log LOG...]
Each program's files in the order of its processes, which must all have the same
limits. Prints one line of JSON. The exit status is 1 if something is wrong and 2
if a file cannot be used.)";

struct Files {
  std::vector<std::string> world;
  std::vector<std::string> maker;
  std::vector<std::string> wire_logs;
  std::vector<std::string> fit_logs;
};

Files ReadOptions(std::span<char* const> arguments) {
  Files files;
  std::vector<std::string>* list = nullptr;
  for (const std::string_view argument : arguments) {
    if (argument == "--world") {
      list = &files.world;
    } else if (argument == "--maker") {
      list = &files.maker;
    } else if (argument == "--wire-log") {
      list = &files.wire_logs;
    } else if (argument == "--fit-log") {
      list = &files.fit_logs;
    } else if (argument.starts_with("--") || list == nullptr) {
      throw UserError(kUsage);
    } else {
      list->emplace_back(argument);
    }
  }
  if (files.world.empty() || files.maker.empty() || files.wire_logs.empty())
    throw UserError(kUsage);
  return files;
}

// `file` must stay.
JournalReader OpenJournal(const std::string& path, const MappedFile& file) {
  const auto journal = JournalReader::Open(file.bytes());
  if (!journal) throw UserError(path + " is not a journal");
  return *journal;
}

FileStart OpenWireLog(const std::string& path, const MappedFile& file) {
  const auto start = ReadFileStart(kWireLogMagic, file.bytes());
  if (!start) throw UserError(path + " is not a wire log");
  return *start;
}

void PrintErrors(const std::vector<std::string>& errors) {
  std::cout << R"("errors": [)";
  for (const std::string& error : errors) {
    // No error holds a quotation mark or a backslash.
    std::cout << (&error == errors.data() ? "\"" : ", \"") << error << "\"";
  }
  std::cout << "]";
}

// What decides how many messages the participants may send.
auto LimitsOf(const WorldConfig& world) {
  return std::tuple(world.quoters, world.snipers, world.sniper_limit,
                    world.throttle_limit, world.throttle_window);
}

int Main(std::span<char* const> arguments) {
  const Files files = ReadOptions(arguments);
  // Each program knows its own side of the rules.
  const auto config_of = [](const std::string& path) {
    const MappedFile file(path);
    return ReadConfig(OpenJournal(path, file).config()).scenario.config;
  };
  const WorldConfig world = config_of(files.world.front()).world;
  const std::int64_t max_position =
      config_of(files.maker.front()).maker.max_position;
  Verifier verifier(world, max_position);
  for (const std::string& path : files.world) {
    if (LimitsOf(config_of(path).world) != LimitsOf(world))
      throw UserError(path + " has other message limits than the first world");
    const MappedFile file(path);
    verifier.AddWorldJournal(OpenJournal(path, file));
  }
  for (const std::string& path : files.maker) {
    if (config_of(path).maker.max_position != max_position)
      throw UserError(path + " has another max_position than the first maker");
    const MappedFile file(path);
    verifier.AddMakerJournal(OpenJournal(path, file));
  }
  std::vector<std::string> errors;
  const auto replay = [&errors](const FileStart& log, auto replay_path,
                                std::int64_t& messages) {
    const SimConfig own = ReadConfig(log.config).scenario.config;
    const ReplayResult result =
        replay_path(log.rest, own.maker, MakeExchangeRules(own.world),
                    MakeContracts(own.world));
    messages += result.messages;
    if (!result.error.empty()) errors.push_back("replay: " + result.error);
  };
  std::int64_t messages = 0;
  for (const std::string& path : files.wire_logs) {
    const MappedFile file(path);
    const FileStart log = OpenWireLog(path, file);
    verifier.AddWireLog(log.rest);
    replay(log, ReplayHotPath, messages);
  }
  std::int64_t surfaces = 0;
  for (const std::string& path : files.fit_logs) {
    const MappedFile file(path);
    const FileStart log = OpenWireLog(path, file);
    verifier.AddFitLog(log.rest);
    replay(log, ReplayFitPath, surfaces);
  }
  verifier.Finish();
  errors.insert(errors.end(), verifier.errors().begin(),
                verifier.errors().end());

  const Verifier::Counts& counts = verifier.counts();
  const std::vector<std::pair<const char*, std::int64_t>> numbers = {
      {"trades", counts.trades},
      {"hedges", counts.hedges},
      {"mass_quotes", counts.mass_quotes},
      {"throttled", counts.throttled},
      {"audits", counts.audits},
      {"gaps", counts.gaps},
      {"gaps_closed_by_snapshot", counts.gaps_closed_by_snapshot},
      {"packets", counts.packets},
      {"only_on_line_b", counts.only_on_line_b},
      {"bypassed", counts.bypassed},
      {"logons", counts.logons},
      {"epochs", counts.epochs},
      {"killed_processes", counts.killed_processes},
      {"packets_dropped", counts.packets_dropped},
      {"fits", counts.fits},
      {"accepted_fits", counts.accepted_fits},
      {"doubtful_fits", counts.doubtful_fits},
      {"own_orders", counts.own_orders},
      {"replayed_messages", messages},
      {"replayed_surfaces", surfaces}};
  std::cout << "{";
  for (const auto& [name, value] : numbers)
    std::cout << "\"" << name << "\": " << value << ", ";
  PrintErrors(errors);
  std::cout << "}\n";
  return errors.empty() ? 0 : 1;
}

}  // namespace
}  // namespace strikeline

int main(int argc, char** argv) {
  try {
    return strikeline::Main(
        std::span(argv, static_cast<std::size_t>(argc)).subspan(1));
  } catch (const std::exception& error) {
    std::cerr << error.what() << "\n";
    return 2;
  }
}
