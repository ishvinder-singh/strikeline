#ifndef STRIKELINE_BASE_CONFIG_H_
#define STRIKELINE_BASE_CONFIG_H_

#include <cstdint>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "base/time.h"

namespace strikeline {

// Reads files of this form:
//
//   [maker]
//   quote_size = 10       # a comment
//   gap_grace = 200us     # times need a unit: ns, us, ms or s
//
// Each component registers its keys with a variable that holds the default.
// Anything unexpected in the file is an error.
class Config {
 public:
  // The variables must outlive this object.
  void AddInteger(std::string section, std::string key, std::int64_t* value,
                  std::int64_t low, std::int64_t high);
  void AddTime(std::string section, std::string key, TimeNs* value, TimeNs low,
               TimeNs high);
  void AddReal(std::string section, std::string key, double* value, double low,
               double high);
  // Comma-separated. Each number must lie in the range.
  void AddRealList(std::string section, std::string key,
                   std::vector<double>* value, double low, double high);
  void AddText(std::string section, std::string key, std::string* value);
  // Like text, but Write leaves it out, because where a file lies is not a
  // property of the run.
  void AddPath(std::string section, std::string key, std::string* value);
  void AddChoice(std::string section, std::string key, std::string* value,
                 std::vector<std::string> choices);

  // Returns an empty string, or the first error with its line number. After an
  // error, some variables may have changed.
  [[nodiscard]] std::string Read(std::string_view text);

  // All keys with their current values, in a form that Read accepts, without
  // paths.
  [[nodiscard]] std::string Write() const;

 private:
  struct Integer {
    std::int64_t* value;
    std::int64_t low, high;
  };
  struct Time {
    TimeNs* value;
    TimeNs low, high;
  };
  struct Real {
    double* value;
    double low, high;
  };
  struct RealList {
    std::vector<double>* value;
    double low, high;
  };
  struct Text {
    std::string* value;
    std::vector<std::string> choices = {};  // empty: any text
    bool is_path = false;
  };
  struct Entry {
    std::string section;
    std::string key;
    std::variant<Integer, Time, Real, RealList, Text> target;
    bool seen = false;
  };

  static std::string Assign(const Integer& target, std::string_view text);
  static std::string Assign(const Time& target, std::string_view text);
  static std::string Assign(const Real& target, std::string_view text);
  static std::string Assign(const RealList& target, std::string_view text);
  static std::string Assign(const Text& target, std::string_view text);
  std::string ReadLine(std::string_view line, std::string& section);
  Entry* Find(std::string_view section, std::string_view key);

  std::vector<Entry> entries_;
};

}  // namespace strikeline

#endif  // STRIKELINE_BASE_CONFIG_H_
