#include "base/text.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "base/check.h"
#include "base/time.h"

namespace strikeline {
namespace {

struct Unit {
  std::string_view name;
  TimeNs size;
};
// "s" comes last, because the other names end with it.
constexpr std::array<Unit, 4> kUnits = {
    {{"ns", 1}, {"us", kMicrosecond}, {"ms", kMillisecond}, {"s", kSecond}}};

template <class Number>
bool ParseWhole(std::string_view text, Number& number) {
  const char* end = text.data() + text.size();
  const auto [stop, error] = std::from_chars(text.data(), end, number);
  return error == std::errc() && stop == end;
}

template <class Number>
std::string FormatNumber(Number number) {
  std::array<char, 32> buffer{};
  const auto [end, error] =
      std::to_chars(buffer.data(), buffer.data() + buffer.size(), number);
  SL_CHECK(error == std::errc());
  return {buffer.data(), end};
}

}  // namespace

std::string_view Trim(std::string_view text) {
  constexpr std::string_view kSpace = " \t\r";
  const std::size_t first = text.find_first_not_of(kSpace);
  if (first == std::string_view::npos) return {};
  return text.substr(first, text.find_last_not_of(kSpace) - first + 1);
}

std::string Quote(std::string_view text) {
  return "'" + std::string(text) + "'";
}

std::string Parse(std::string_view text, std::int64_t& number) {
  return ParseWhole(text, number) ? "" : Quote(text) + " is not a whole number";
}

std::string Parse(std::string_view text, double& number) {
  return ParseWhole(text, number) ? "" : Quote(text) + " is not a number";
}

std::string ParseTime(std::string_view text, TimeNs& time) {
  for (const Unit& unit : kUnits) {
    std::int64_t count = 0;
    if (!text.ends_with(unit.name) ||
        !ParseWhole(Trim(text.substr(0, text.size() - unit.name.size())),
                    count)) {
      continue;
    }
    if (count < 0 || count > std::numeric_limits<TimeNs>::max() / unit.size)
      return Quote(text) + " is out of range";
    time = count * unit.size;
    return {};
  }
  return Quote(text) + " is not a whole number with a unit (ns, us, ms, s)";
}

std::string Format(std::int64_t number) { return FormatNumber(number); }
std::string Format(double number) { return FormatNumber(number); }

std::vector<std::string_view> SplitFields(std::string_view line) {
  std::vector<std::string_view> fields;
  while (true) {
    const std::size_t comma = std::min(line.find(','), line.size());
    fields.push_back(Trim(line.substr(0, comma)));
    if (comma == line.size()) return fields;
    line.remove_prefix(comma + 1);
  }
}

}  // namespace strikeline
