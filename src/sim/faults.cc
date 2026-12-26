#include "sim/faults.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

#include "base/random.h"
#include "base/text.h"
#include "base/time.h"

namespace strikeline {
namespace {

constexpr std::uint32_t kFaultNumbers = 100;  // a component of Random

enum class Lines : std::uint8_t { kNone, kOne, kBoth, kAny };

// What a fault looks like in a file, and how large a profile makes it.
struct Rule {
  FaultType type;
  std::string_view name;
  Lines lines;
  std::int64_t max_count;  // 0: has no count
  TimeNs max_duration;     // 0: has no duration
  bool is_lossy;           // belongs to the profile "lossy"
};
constexpr std::array kRules = {
    Rule{FaultType::kLostPacket, "F1", Lines::kOne, 1, 0, true},
    Rule{FaultType::kLostOnBoth, "F2", Lines::kBoth, 1, 0, true},
    Rule{FaultType::kBurst, "F3", Lines::kAny, 200, 0, true},
    Rule{FaultType::kRepeatOrDelay, "F4", Lines::kAny, 3, 5 * kMillisecond,
         true},
    Rule{FaultType::kDeadLine, "F5", Lines::kOne, 0, 5 * kSecond, true},
    Rule{FaultType::kDeadLines, "F6", Lines::kBoth, 0, kSecond, false},
    Rule{FaultType::kLostSnapshots, "F7", Lines::kNone, 20, 0, true},
    Rule{FaultType::kStall, "F8", Lines::kNone, 0, 50 * kMillisecond, false},
    Rule{FaultType::kCut, "F9", Lines::kNone, 1'000, 0, false},
    Rule{FaultType::kPause, "F10", Lines::kNone, 0, 20 * kMillisecond, false},
    Rule{FaultType::kClientRestart, "F11", Lines::kNone, 0, 0, false},
    Rule{FaultType::kRestart, "F12", Lines::kNone, 0, 0, false},
    Rule{FaultType::kNoFit, "F13", Lines::kNone, 0, 5 * kSecond, false},
    Rule{FaultType::kSnapshot, "snapshot", Lines::kNone, 0, 0, false}};

const Rule& RuleOf(FaultType type) {
  return *std::ranges::find(kRules, type, &Rule::type);
}

// Null for an unknown name.
const Rule* FindRule(std::string_view name) {
  for (const Rule& rule : kRules) {
    if (rule.name == name) return &rule;
  }
  return nullptr;
}

std::string ReadLines(std::string_view text, const Rule& rule, Fault& fault) {
  fault.line_a = text == "a" || text == "ab";
  fault.line_b = text == "b" || text == "ab";
  const bool both = fault.line_a && fault.line_b;
  const bool none = text == "-";
  if (!none && !fault.line_a && !fault.line_b)
    return Quote(text) + " is not one of a b ab -";
  if (none != (rule.lines == Lines::kNone) ||
      (both && rule.lines == Lines::kOne) ||
      (!both && rule.lines == Lines::kBoth)) {
    return std::string(rule.name) + " cannot have the lines " + Quote(text);
  }
  return {};
}

std::string ReadSize(std::string_view text, const Rule& rule, Fault& fault) {
  // An experiment may go beyond what the profiles draw.
  constexpr std::int64_t kMaxCount = 1'000'000;
  constexpr TimeNs kMaxDuration = 1'000'000 * kSecond;
  if (rule.max_count == 0 && rule.max_duration == 0) {
    return text == "-" ? "" : std::string(rule.name) + " has no size, write -";
  }
  std::int64_t count = 0;
  if (rule.max_count > 0 && Parse(text, count).empty()) {
    if (count < 1 || count > kMaxCount) return Quote(text) + " is out of range";
    fault.count = count;
    return {};
  }
  if (rule.max_duration > 0) {
    std::string error = ParseTime(text, fault.duration);
    if (!error.empty()) return error;
    const bool fits = fault.duration > 0 && fault.duration <= kMaxDuration;
    return fits ? "" : Quote(text) + " is out of range";
  }
  return Quote(text) + " is not a count";
}

}  // namespace

std::string ReadFaults(std::string_view text, std::vector<Fault>& faults) {
  faults.clear();
  return ForEachLine(text, [&](std::string_view line) -> std::string {
    const std::vector<std::string_view> fields = SplitFields(line);
    if (fields.size() != 4) return "expected time, fault, lines, size";
    Fault fault;
    std::string error = ParseTime(fields[0], fault.start);
    if (!error.empty()) return error;
    const Rule* const rule = FindRule(fields[1]);
    if (rule == nullptr) return "unknown fault " + Quote(fields[1]);
    fault.type = rule->type;
    error = ReadLines(fields[2], *rule, fault);
    if (error.empty()) error = ReadSize(fields[3], *rule, fault);
    if (error.empty()) faults.push_back(fault);
    return error;
  });
}

std::string Describe(const Fault& fault) {
  std::string lines = fault.line_a ? "a" : "";
  if (fault.line_b) lines += "b";
  std::string size = "-";
  if (fault.count > 0) size = std::to_string(fault.count);
  if (fault.duration > 0) size = std::to_string(fault.duration) + "ns";
  return std::to_string(fault.start) + "ns, " +
         std::string(RuleOf(fault.type).name) + ", " +
         (lines.empty() ? "-" : lines) + ", " + size;
}

std::vector<Fault> DrawFaults(std::string_view profile, std::uint64_t seed,
                              TimeNs duration, bool fits) {
  std::vector<Fault> faults;
  if (profile == "calm") return faults;
  std::vector<Rule> rules;
  std::ranges::copy_if(kRules, std::back_inserter(rules), [&](const Rule& r) {
    return r.type != FaultType::kSnapshot && r.type != FaultType::kNoFit &&
           (profile == "hostile" || r.is_lossy);
  });

  Random random(seed, kFaultNumbers, 0);
  const std::int64_t number = 1 + random.Index(10);
  for (std::int64_t i = 0; i < number; ++i) {
    // The same draws for every fault, whichever it is.
    const double start = random.Uniform() * static_cast<double>(duration) / 2;
    const Rule& rule =
        rules[static_cast<std::size_t>(random.Index(std::ssize(rules)))];
    const std::int64_t line = random.Index(3);
    const bool prefers_count = random.Index(2) == 1;
    // The square makes small faults more frequent than large ones.
    const double uniform = random.Uniform();
    const auto draw_size = [size = uniform * uniform](std::int64_t max) {
      return 1 + static_cast<std::int64_t>(size * static_cast<double>(max));
    };

    Fault fault{.start = static_cast<TimeNs>(start), .type = rule.type};
    if (rule.lines == Lines::kBoth ||
        (rule.lines == Lines::kAny && line == 2)) {
      fault.line_a = fault.line_b = true;
    } else if (rule.lines != Lines::kNone) {
      fault.line_a = line % 2 == 0;
      fault.line_b = !fault.line_a;
    }
    if (rule.max_count > 0 && (prefers_count || rule.max_duration == 0)) {
      fault.count = draw_size(rule.max_count);
    } else if (rule.max_duration > 0) {
      fault.duration = draw_size(rule.max_duration);
    }
    faults.push_back(fault);
  }
  // Last, so that the other faults are the same for every market maker.
  if (fits && profile == "hostile" && random.Index(2) == 1) {
    const auto longest =
        static_cast<double>(RuleOf(FaultType::kNoFit).max_duration);
    const double start = random.Uniform() * static_cast<double>(duration) / 2;
    faults.push_back(
        {.start = static_cast<TimeNs>(start),
         .type = FaultType::kNoFit,
         .duration = 1 + static_cast<TimeNs>(random.Uniform() * longest)});
  }
  std::ranges::stable_sort(faults, {}, &Fault::start);
  return faults;
}

std::vector<Fault> ShrinkFaults(
    std::vector<Fault> faults,
    const std::function<bool(const std::vector<Fault>&)>& fails) {
  for (bool removed_one = true; removed_one;) {
    removed_one = false;
    for (std::size_t i = faults.size(); i > 0; --i) {
      std::vector<Fault> fewer = faults;
      fewer.erase(fewer.begin() + static_cast<std::ptrdiff_t>(i - 1));
      if (!fails(fewer)) continue;
      faults = fewer;
      removed_one = true;
    }
  }
  return faults;
}

}  // namespace strikeline
