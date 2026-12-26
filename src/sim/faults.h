#ifndef STRIKELINE_SIM_FAULTS_H_
#define STRIKELINE_SIM_FAULTS_H_

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "base/time.h"

namespace strikeline {

enum class FaultType : std::uint8_t {
  kLostPacket,     // on one line
  kLostOnBoth,     // the same packet on both lines
  kBurst,          // several packets in a row
  kRepeatOrDelay,  // `count` more copies, or a delay that other packets do not
                   // have
  kDeadLine,       // one line loses everything for a time
  kDeadLines,      // both lines do
  kLostSnapshots,  // the next snapshot packets
  kStall,          // nothing arrives over TCP for a time
  kCut,            // the TCP connection ends after `count` more bytes, in
                   // whichever direction they go
  kPause,          // the client does nothing for a time
  kClientRestart,  // the client loses its memory and its connection
  kRestart,        // of the exchange
  kNoFit,          // the market maker's fits have no results for a time
  kSnapshot,       // no fault: a snapshot of the future outside the schedule
};

// Something that goes wrong in a run. Losses, copies and delays hit each
// channel, beginning with its next packet that changes the book, because the
// loss of one heartbeat shows nothing.
struct Fault {
  TimeNs start = 0;
  FaultType type = FaultType::kLostPacket;
  bool line_a = false;
  bool line_b = false;
  std::int64_t count = 0;
  TimeNs duration = 0;

  bool operator==(const Fault&) const = default;
};

// Lines like "207199us, F2, ab, 1" or "3s, F5, a, 500ms": time, fault, lines,
// and a count or a duration. "-" stands for a field that the fault does not
// have. Returns an error message or an empty string.
[[nodiscard]] std::string ReadFaults(std::string_view text,
                                     std::vector<Fault>& faults);
// One such line, without its end.
[[nodiscard]] std::string Describe(const Fault& fault);

// The faults of a profile, "calm", "lossy" or "hostile". They begin in the
// first half of the run, so that the second half can show the recovery. Only a
// market maker that `fits` the volatility can have the fault kNoFit.
[[nodiscard]] std::vector<Fault> DrawFaults(std::string_view profile,
                                            std::uint64_t seed, TimeNs duration,
                                            bool fits = false);

// Leaves out faults one by one for as long as `fails` says that the rest still
// makes the run fail. In the end, every fault that is left is needed.
[[nodiscard]] std::vector<Fault> ShrinkFaults(
    std::vector<Fault> faults,
    const std::function<bool(const std::vector<Fault>&)>& fails);

}  // namespace strikeline

#endif  // STRIKELINE_SIM_FAULTS_H_
