// Runs many simulations at the same time and checks that every invariant holds
// in each of them. Each seed also draws the settings and the faults.
//
//   dst SCENARIO PROFILE FIRST-LAST [--coverage]
//
// With --coverage, it also checks that the runs reached every situation that
// the market maker must be able to handle.

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <iostream>
#include <map>
#include <mutex>
#include <span>
#include <string>
#include <thread>
#include <vector>

#include "apps/scenario.h"
#include "base/time.h"
#include "base/types.h"
#include "feed/feed_handler.h"
#include "journal/journal.h"
#include "journal/records.h"
#include "maker/hot_path.h"
#include "protocol/feed_messages.h"
#include "protocol/order_messages.h"
#include "protocol/stream_decoder.h"
#include "protocol/wire.h"
#include "sim/faults.h"
#include "sim/invariants.h"
#include "sim/maker_client.h"
#include "sim/sim_client.h"
#include "sim/sim_config.h"
#include "sim/simulator.h"
#include "tests/reference/reference_oracle.h"
#include "world/world_config.h"

namespace strikeline {
namespace {

// How often each situation occurred.
using Situations = std::map<std::string, std::int64_t>;

const char* NameOf(MakerState state) {
  switch (state) {
    case MakerState::kKilled:
      return "state killed";
    case MakerState::kOffline:
      return "state offline";
    case MakerState::kNoSurface:
      return "state no surface";
    case MakerState::kBlocked:
      return "state blocked";
    case MakerState::kBlind:
      return "state blind";
    case MakerState::kOut:
      return "state out";
    default:
      return "state quoting";
  }
}

const char* NameOf(FeedState state) {
  switch (state) {
    case FeedState::kWaiting:
      return "feed waiting";
    case FeedState::kGap:
      return "feed gap";
    default:
      return "feed in sync";
  }
}

// What 30 hostile runs must reach. The other codes of the exchange answer only
// messages that a correct market maker never sends.
std::vector<std::string> RequiredSituations() {
  std::vector<std::string> names = {
      "quote status 1",  // new
      "quote status 3",  // deleted
      "quote status 4",  // would have crossed
      "reject 3",        // over the limit
      "reject 7",        // while the exchange's protection blocks quotes
      "fill",
      "resent fill",
      "hedge",
      "quotes deleted",
      "rejected deletion of all"};
  for (const FeedState state :
       {FeedState::kWaiting, FeedState::kInSync, FeedState::kGap}) {
    names.emplace_back(NameOf(state));
  }
  for (const MakerState state :
       {MakerState::kOffline, MakerState::kNoSurface, MakerState::kBlocked,
        MakerState::kBlind, MakerState::kOut, MakerState::kQuoting}) {
    names.emplace_back(NameOf(state));
  }
  for (int number = 1; number <= 13; ++number)
    names.push_back("fault F" + std::to_string(number));
  return names;
}

// Notes what happens to the market maker.
class WatchedMaker final : public MakerClient {
 public:
  WatchedMaker(const SimConfig& config, Situations& situations)
      : MakerClient(config), situations_(situations) {}

  void OnFeedPacket(TimeNs now, Product channel, FeedStream stream,
                    std::span<const std::byte> packet,
                    ClientSink& sink) override {
    MakerClient::OnFeedPacket(now, channel, stream, packet, sink);
    NoteState();
  }
  void OnTimer(TimeNs now, ClientSink& sink) override {
    MakerClient::OnTimer(now, sink);
    NoteState();
  }
  void OnConnected(TimeNs now, ClientSink& sink) override {
    decoder_.Reset();
    MakerClient::OnConnected(now, sink);
  }
  void OnOrderBytes(TimeNs now, std::span<const std::byte> bytes,
                    ClientSink& sink) override {
    const bool is_readable =
        decoder_.Feed(bytes, [this](std::span<const std::byte> message) {
          Note(message);
          return true;
        });
    if (!is_readable) ++situations_["unreadable message"];
    MakerClient::OnOrderBytes(now, bytes, sink);
    NoteState();
  }

 private:
  void NoteState() {
    ++situations_[NameOf(maker()->state())];
    ++situations_[NameOf(maker()->feed().state())];
  }
  void Note(std::span<const std::byte> message) {
    const auto header = Load<MessageHeader>(message);
    if (header.type == MessageType::kReject) {
      const auto reason = Load<Reject>(message).reason;
      ++situations_["reject " + std::to_string(static_cast<int>(reason))];
    } else if (header.type == MessageType::kFill) {
      ++situations_[(header.flags & kResent) != 0 ? "resent fill" : "fill"];
      if (Load<Fill>(message).is_quote == 0) ++situations_["hedge"];
    } else if (header.type == MessageType::kQuotesDeleted) {
      ++situations_["quotes deleted"];
    } else if (header.type == MessageType::kMassQuoteAck) {
      for (const std::byte status : message.subspan(sizeof(MassQuoteAck))) {
        for (const int side : {std::to_integer<int>(status) % 16,
                               std::to_integer<int>(status) / 16}) {
          ++situations_["quote status " + std::to_string(side)];
        }
      }
    }
  }

  Situations& situations_;
  StreamDecoder decoder_{Sender::kExchange};
};

// The market maker must repeat such a deletion.
std::int64_t CountRejectedDeletions(std::span<const std::byte> journal) {
  std::int64_t count = 0;
  const auto reader = JournalReader::Open(journal);
  for (std::size_t i = 0; reader && i < reader->size(); ++i) {
    const Record record = (*reader)[i];
    if (record.type != RecordType::kRequest) continue;
    const auto request = BodyOf<RequestHandled>(record);
    if (request.participant == kMaker && request.reject_reason != 0 &&
        MessageType{request.message_type} == MessageType::kDeleteAllQuotes) {
      ++count;
    }
  }
  return count;
}

struct Result {
  std::string violation;  // empty: every invariant held
  Situations situations;
};

Result RunSeed(SimInput input, std::int64_t seed) {
  Result result;
  input.config.world.seed = seed;
  DrawSettings(static_cast<std::uint64_t>(seed), input.config);
  input.faults = DrawFaults(
      input.config.profile, static_cast<std::uint64_t>(seed),
      input.config.world.duration, input.config.maker.vol_source == "fitted");
  for (const Fault& fault : input.faults) {
    const int number = static_cast<int>(fault.type) + 1;
    ++result.situations["fault F" + std::to_string(number)];
  }
  WatchedMaker client(input.config, result.situations);
  ReferenceOracle oracle(MakeExchangeConfig(input.config.world));
  Simulator simulator(input, client, &oracle);
  simulator.Run();
  result.situations["rejected deletion of all"] =
      CountRejectedDeletions(simulator.journal());
  if (const auto& violation = simulator.violation()) {
    result.violation = violation->invariant + " violated at " +
                       std::to_string(violation->time) +
                       " ns: " + violation->what;
  }
  return result;
}

int Main(const std::vector<std::string>& arguments) {
  const bool wants_coverage =
      arguments.size() == 4 && arguments[3] == "--coverage";
  if (arguments.size() != 3 && !wants_coverage)
    throw UserError("usage: dst SCENARIO PROFILE FIRST-LAST [--coverage]");
  const SeedRange seeds = ReadSeeds(arguments[2]);
  const SimInput input = ReadScenario(
      arguments[0], {"sim.profile=" + arguments[1], "world.duration=20s"});

  std::atomic<std::int64_t> next_seed = seeds.first;
  std::mutex mutex;  // of the variables below
  Situations situations;
  std::map<std::int64_t, std::string> violations;
  const auto work = [&] {
    // Each seed is taken once. Nothing else depends on the counter.
    while (true) {
      const std::int64_t seed =
          next_seed.fetch_add(1, std::memory_order_relaxed);
      if (seed > seeds.last) return;
      const Result result = RunSeed(input, seed);
      const std::scoped_lock lock(mutex);
      if (!result.violation.empty()) violations[seed] = result.violation;
      for (const auto& [name, count] : result.situations)
        situations[name] += count;
    }
  };
  std::vector<std::thread> threads;
  const unsigned processors = std::max(1U, std::thread::hardware_concurrency());
  threads.reserve(processors);
  for (unsigned i = 0; i < processors; ++i) threads.emplace_back(work);
  for (std::thread& thread : threads) thread.join();

  for (const auto& [seed, violation] : violations) {
    std::cout << "seed " << seed << ": " << violation << "\n  sl_sim "
              << arguments[0]
              << " --draw --set world.duration=20s --set sim.profile="
              << arguments[1] << " --seeds " << seed << "-" << seed
              << " --shrink\n";
  }
  std::cout << violations.size() << " of " << seeds.last - seeds.first + 1
            << " runs failed\n";
  std::int64_t missing = 0;
  if (wants_coverage) {
    for (const std::string& name : RequiredSituations()) {
      const std::int64_t count = situations[name];
      std::cout << name << ": " << count << (count == 0 ? "  MISSING" : "")
                << "\n";
      if (count == 0) ++missing;
    }
  }
  return violations.empty() && missing == 0 ? 0 : 1;
}

}  // namespace
}  // namespace strikeline

int main(int argc, char** argv) {
  try {
    return strikeline::Main(std::vector<std::string>(argv + 1, argv + argc));
  } catch (const std::exception& error) {
    std::cerr << error.what() << "\n";
    return 2;
  }
}
