#include "base/config.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "base/text.h"
#include "base/time.h"

namespace strikeline {
namespace {

// Written so that a NaN is out of range.
template <typename Number>
std::string CheckRange(Number number, Number low, Number high) {
  if (number >= low && number <= high) return {};
  return Format(number) + " is not between " + Format(low) + " and " +
         Format(high);
}

std::string FormatValue(const std::vector<double>& numbers) {
  std::string text;
  for (const double number : numbers)
    text += (text.empty() ? "" : ", ") + Format(number);
  return text;
}

}  // namespace

void Config::AddInteger(std::string section, std::string key,
                        std::int64_t* value, std::int64_t low,
                        std::int64_t high) {
  entries_.push_back(
      {std::move(section), std::move(key), Integer{value, low, high}});
}

void Config::AddTime(std::string section, std::string key, TimeNs* value,
                     TimeNs low, TimeNs high) {
  entries_.push_back(
      {std::move(section), std::move(key), Time{value, low, high}});
}

void Config::AddReal(std::string section, std::string key, double* value,
                     double low, double high) {
  entries_.push_back(
      {std::move(section), std::move(key), Real{value, low, high}});
}

void Config::AddRealList(std::string section, std::string key,
                         std::vector<double>* value, double low, double high) {
  entries_.push_back(
      {std::move(section), std::move(key), RealList{value, low, high}});
}

void Config::AddText(std::string section, std::string key, std::string* value) {
  entries_.push_back({std::move(section), std::move(key), Text{value}});
}

void Config::AddPath(std::string section, std::string key, std::string* value) {
  entries_.push_back({std::move(section), std::move(key),
                      Text{.value = value, .is_path = true}});
}

void Config::AddChoice(std::string section, std::string key, std::string* value,
                       std::vector<std::string> choices) {
  entries_.push_back(
      {std::move(section), std::move(key), Text{value, std::move(choices)}});
}

std::string Config::Read(std::string_view text) {
  for (Entry& entry : entries_) entry.seen = false;
  std::string section;
  return ForEachLine(
      text, [&](std::string_view line) { return ReadLine(line, section); });
}

std::string Config::ReadLine(std::string_view line, std::string& section) {
  if (line.front() == '[') {
    if (line.back() != ']') return "missing ']'";
    section = Trim(line.substr(1, line.size() - 2));
    const bool known = std::ranges::any_of(
        entries_, [&](const Entry& entry) { return entry.section == section; });
    return known ? "" : "unknown section " + Quote(section);
  }
  const std::size_t equals = line.find('=');
  if (equals == std::string_view::npos) return "expected 'key = value'";
  const std::string_view key = Trim(line.substr(0, equals));
  Entry* entry = Find(section, key);
  if (entry == nullptr)
    return "unknown key " + Quote(key) + " in section " + Quote(section);
  if (entry->seen) return "repeated key " + Quote(key);
  entry->seen = true;
  const std::string_view value = Trim(line.substr(equals + 1));
  const std::string error = std::visit(
      [&](const auto& target) { return Assign(target, value); }, entry->target);
  return error.empty() ? error : std::string(key) + ": " + error;
}

Config::Entry* Config::Find(std::string_view section, std::string_view key) {
  const auto found = std::ranges::find_if(entries_, [&](const Entry& entry) {
    return entry.section == section && entry.key == key;
  });
  return found == entries_.end() ? nullptr : &*found;
}

std::string Config::Assign(const Integer& target, std::string_view text) {
  std::string error = Parse(text, *target.value);
  if (!error.empty()) return error;
  return CheckRange(*target.value, target.low, target.high);
}

std::string Config::Assign(const Time& target, std::string_view text) {
  std::string error = ParseTime(text, *target.value);
  if (!error.empty()) return error;
  error = CheckRange(*target.value, target.low, target.high);
  return error.empty() ? error : error + " ns";
}

std::string Config::Assign(const Real& target, std::string_view text) {
  std::string error = Parse(text, *target.value);
  if (!error.empty()) return error;
  return CheckRange(*target.value, target.low, target.high);
}

std::string Config::Assign(const RealList& target, std::string_view text) {
  target.value->clear();
  for (const std::string_view field : SplitFields(text)) {
    double number = 0;
    std::string error = Assign(Real{&number, target.low, target.high}, field);
    if (!error.empty()) return error;
    target.value->push_back(number);
  }
  return {};
}

std::string Config::Assign(const Text& target, std::string_view text) {
  if (!target.choices.empty() &&
      std::ranges::find(target.choices, text) == target.choices.end()) {
    std::string error = Quote(text) + " is not one of";
    for (const std::string& choice : target.choices) error += " " + choice;
    return error;
  }
  *target.value = text;
  return {};
}

std::string Config::Write() const {
  struct Formatter {
    std::string operator()(const Integer& target) const {
      return Format(*target.value);
    }
    std::string operator()(const Time& target) const {
      return Format(*target.value) + "ns";
    }
    std::string operator()(const Real& target) const {
      return Format(*target.value);
    }
    std::string operator()(const RealList& target) const {
      return FormatValue(*target.value);
    }
    std::string operator()(const Text& target) const { return *target.value; }
  };
  std::string text;
  std::string_view section;
  for (const Entry& entry : entries_) {
    const Text* const as_text = std::get_if<Text>(&entry.target);
    if (as_text != nullptr && as_text->is_path) continue;
    if (entry.section != section) text += "[" + entry.section + "]\n";
    section = entry.section;
    text += entry.key + " = " + std::visit(Formatter{}, entry.target) + "\n";
  }
  return text;
}

}  // namespace strikeline
