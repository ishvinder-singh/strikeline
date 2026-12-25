// Checks the files of a live run against each other, and gives the market
// maker's input to a new one.

#include <cstddef>
#include <cstdint>
#include <exception>
#include <iostream>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "apps/scenario.h"
#include "journal/journal.h"
#include "live/replay.h"
#include "live/verifier.h"
#include "live/wire_log.h"
#include "sim/sim_config.h"
#include "world/world_config.h"

namespace strikeline {
namespace {

constexpr const char* kUsage =
    R"(sl_verify --world JOURNAL... --maker JOURNAL... --wire-log LOG...
Each program's files in the order of its processes. Prints one line of JSON. The
exit status is 1 if something is wrong and 2 if a file cannot be read.)";

struct Files {
  std::vector<std::string> world;
  std::vector<std::string> maker;
  std::vector<std::string> wire_logs;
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

std::span<const std::byte> BytesOf(const std::string& content) {
  return std::as_bytes(std::span(content));
}

// `content` is that of the file and must stay.
JournalReader OpenJournal(const std::string& path, const std::string& content) {
  const auto journal = JournalReader::Open(BytesOf(content));
  if (!journal) throw UserError(path + " is not a journal");
  return *journal;
}

FileStart OpenWireLog(const std::string& path, const std::string& content) {
  const auto start = ReadFileStart(kWireLogMagic, BytesOf(content));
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

int Main(std::span<char* const> arguments) {
  const Files files = ReadOptions(arguments);
  const std::string& first = files.world.front();
  const std::string first_content = ReadFile(first);
  const SimConfig config =
      ReadConfig(OpenJournal(first, first_content).config()).scenario.config;

  Verifier verifier(config.world, config.maker.max_position);
  for (const std::string& path : files.world) {
    const std::string content = ReadFile(path);
    verifier.AddWorldJournal(OpenJournal(path, content));
  }
  for (const std::string& path : files.maker) {
    const std::string content = ReadFile(path);
    verifier.AddMakerJournal(OpenJournal(path, content));
  }
  std::vector<std::string> errors;
  std::int64_t messages = 0;
  for (const std::string& path : files.wire_logs) {
    const std::string content = ReadFile(path);
    const FileStart log = OpenWireLog(path, content);
    verifier.AddWireLog(log.rest);
    const SimConfig own = ReadConfig(log.config).scenario.config;
    const ReplayResult result =
        Replay(log.rest, own.maker, MakeExchangeRules(own.world),
               MakeContracts(own.world), MakeSurface(own.world));
    messages += result.messages;
    if (!result.error.empty()) errors.push_back("replay: " + result.error);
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
      {"logons", counts.logons},
      {"epochs", counts.epochs},
      {"killed_processes", counts.killed_processes},
      {"packets_dropped", counts.packets_dropped},
      {"replayed_messages", messages}};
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
