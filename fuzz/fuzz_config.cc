#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "base/check.h"
#include "base/config.h"
#include "base/time.h"

// Any text is either refused, or its values survive being written and read
// again.
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data,
                                      std::size_t size);

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data,
                                      std::size_t size) {
  std::int64_t integer = 1;
  strikeline::TimeNs time = 1;
  double real = 1;
  std::vector<double> list = {1};
  std::string text;
  std::string choice = "x";
  strikeline::Config config;
  config.AddInteger("a", "i", &integer, -100, 100);
  config.AddTime("a", "t", &time, 0, strikeline::kSecond);
  config.AddReal("a", "r", &real, -1e300, 1e300);
  config.AddRealList("b", "l", &list, 0, 10);
  config.AddText("b", "s", &text);
  config.AddChoice("b", "c", &choice, {"x", "y"});

  // libFuzzer passes bytes; text is made of char, and the two may alias.
  const std::string_view input(reinterpret_cast<const char*>(data), size);
  if (!config.Read(input).empty()) return 0;
  const std::string written = config.Write();
  SL_CHECK(config.Read(written).empty());
  SL_CHECK(config.Write() == written);
  return 0;
}
