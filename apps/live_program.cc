#include "apps/live_program.h"

#include <atomic>
#include <csignal>
#include <cstddef>
#include <cstdio>
#include <exception>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "apps/scenario.h"

namespace strikeline {
namespace {

constinit std::atomic<bool> stop = false;
static_assert(std::atomic<bool>::is_always_lock_free);

}  // namespace

LiveInput ReadLiveArguments(std::span<char* const> arguments,
                            const char* usage) {
  std::string scenario;
  std::vector<std::string> settings;
  for (std::size_t i = 0; i < arguments.size(); ++i) {
    const std::string_view argument = arguments[i];
    if (argument == "--set" && i + 1 < arguments.size()) {
      settings.emplace_back(arguments[++i]);
    } else if (argument.starts_with("--") || !scenario.empty()) {
      throw UserError(usage);
    } else {
      scenario = argument;
    }
  }
  if (scenario.empty()) throw UserError(usage);
  return ReadLiveScenario(scenario, settings);
}

const std::atomic<bool>& StopOnSignals() {
  for (const int signal : {SIGINT, SIGTERM})
    std::signal(signal, [](int) { stop.store(true); });
  return stop;
}

int RunProgram(int argc, char** argv, int (*main)(std::span<char* const>)) {
  try {
    return main(std::span(argv, static_cast<std::size_t>(argc)).subspan(1));
  } catch (const std::exception& error) {
    std::fputs(error.what(), stderr);
    std::fputs("\n", stderr);
    return 2;
  }
}

}  // namespace strikeline
