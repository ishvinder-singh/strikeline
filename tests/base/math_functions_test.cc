#include "base/math_functions.h"

#include <charconv>
#include <cmath>
#include <cstddef>
#include <fstream>
#include <map>
#include <string>
#include <system_error>
#include <vector>

#include "base/hash.h"
#include "base/random.h"
#include "gtest/gtest.h"

namespace strikeline {
namespace {

double ParseDouble(const std::string& text) {
  double value = 0;
  const auto [end, error] =
      std::from_chars(text.data(), text.data() + text.size(), value);
  EXPECT_EQ(error, std::errc()) << text;
  EXPECT_EQ(end, text.data() + text.size()) << text;
  return value;
}

// The file comes from analysis/make_math_reference.py, which computes with 50
// digits.
TEST(Math, MatchesReferenceValues) {
  std::ifstream file(SL_TEST_DATA "/math_reference.txt");
  ASSERT_TRUE(file);
  std::map<std::string, int> cases;
  std::string function;
  std::string argument;
  std::string expected;
  while (file >> function >> argument >> expected) {
    SCOPED_TRACE(testing::Message() << function << "(" << argument << ")");
    const double x = ParseDouble(argument);
    const double value = ParseDouble(expected);
    if (function == "exp") {
      EXPECT_NEAR(Exp(x) / value, 1, 1e-15);
    } else if (function == "log") {
      EXPECT_NEAR(Log(x), value, 2e-15);
    } else if (function == "cdf") {
      EXPECT_NEAR(NormCdf(x), value, 1e-15);
    } else if (function == "pdf") {
      EXPECT_NEAR(NormPdf(x), value, 1e-15);
    } else if (function == "inv") {
      EXPECT_NEAR(NormInv(x), value, 1e-14);
    } else {
      FAIL() << "unknown function";
    }
    ++cases[function];
  }
  EXPECT_EQ(cases.size(), 5u);
  for (const auto& [name, count] : cases) EXPECT_GE(count, 1000) << name;
}

TEST(Math, HandlesTheEndsOfTheRange) {
  EXPECT_EQ(Exp(0), 1);
  EXPECT_EQ(Exp(-701), 0);
  EXPECT_GT(Exp(-700), 0);
  EXPECT_NEAR(Exp(700) / 1.0142320547350045e304, 1, 1e-12);
  EXPECT_EQ(Log(1), 0);
  EXPECT_EQ(NormCdf(0), 0.5);
  EXPECT_EQ(NormCdf(-40), 0);
  EXPECT_EQ(NormCdf(40), 1);
  EXPECT_EQ(NormInv(0.5), 0);
}

// The value must be the same on every platform. A change of it changes every
// recorded simulation.
TEST(Math, HashIsPortable) {
  Random random(1, 0, 0);
  Fnv1a hash;
  for (int i = 0; i < 500'000; ++i) {
    hash.Add(Exp(100 * random.Uniform() - 50));
    hash.Add(Log(20 * random.Uniform()));
    hash.Add(NormCdf(20 * random.Uniform() - 10));
    hash.Add(NormInv(random.Uniform()));
  }
  EXPECT_EQ(hash.value(), 0xd096d4331d60aae9u);
}

TEST(Math, ManyValuesAtATimeHaveTheSameBits) {
  std::vector<double> x;
  // Beyond 37 on both sides, where the functions reach 0 and 1.
  for (int i = -4'000; i <= 4'000; ++i) x.push_back(i * 0.01003);
  std::vector<double> results(x.size());
  NormCdf(x, results);
  for (std::size_t i = 0; i < x.size(); ++i)
    ASSERT_EQ(results[i], NormCdf(x[i])) << x[i];
  NormPdf(x, results);
  for (std::size_t i = 0; i < x.size(); ++i)
    ASSERT_EQ(results[i], NormPdf(x[i])) << x[i];
  for (double& value : x) value = Exp(value);
  Log(x, results);
  for (std::size_t i = 0; i < x.size(); ++i)
    ASSERT_EQ(results[i], Log(x[i])) << x[i];
}

}  // namespace
}  // namespace strikeline
