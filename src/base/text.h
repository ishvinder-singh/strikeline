#ifndef STRIKELINE_BASE_TEXT_H_
#define STRIKELINE_BASE_TEXT_H_

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "base/time.h"

// For reading configuration and script files. Functions that can fail return
// an error message, or an empty string.

namespace strikeline {

// Without the spaces at both ends.
std::string_view Trim(std::string_view text);
std::string Quote(std::string_view text);

// The whole text must be one number.
[[nodiscard]] std::string Parse(std::string_view text, std::int64_t& number);
[[nodiscard]] std::string Parse(std::string_view text, double& number);
// A whole number with a unit: ns, us, ms or s.
[[nodiscard]] std::string ParseTime(std::string_view text, TimeNs& time);

std::string Format(std::int64_t number);
// The shortest text that gives the same number again.
std::string Format(double number);

// The parts between commas, each trimmed.
std::vector<std::string_view> SplitFields(std::string_view line);

// Calls on_line(line) for each line that has more than a comment, trimmed and
// without its comment. Stops at the first error and adds its line number.
template <class OnLine>
[[nodiscard]] std::string ForEachLine(std::string_view text, OnLine on_line) {
  for (int number = 1; !text.empty(); ++number) {
    const std::size_t end = std::min(text.find('\n'), text.size());
    const std::string_view line =
        Trim(text.substr(0, std::min(end, text.find('#'))));
    if (!line.empty()) {
      const std::string error = on_line(line);
      if (!error.empty())
        return "line " + std::to_string(number) + ": " + error;
    }
    text.remove_prefix(std::min(end + 1, text.size()));
  }
  return {};
}

}  // namespace strikeline

#endif  // STRIKELINE_BASE_TEXT_H_
