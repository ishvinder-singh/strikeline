#include "base/hash.h"

#include <cstdint>
#include <span>
#include <string_view>

#include "gtest/gtest.h"

namespace strikeline {
namespace {

std::uint64_t HashOf(std::string_view text) {
  Fnv1a hash;
  hash.Add(std::as_bytes(std::span(text)));
  return hash.value();
}

// Test vectors by the authors of FNV:
// http://www.isthe.com/chongo/src/fnv/test_fnv.c
TEST(Hash, MatchesPublishedVectors) {
  EXPECT_EQ(HashOf(""), 0xcbf29ce484222325u);
  EXPECT_EQ(HashOf("a"), 0xaf63dc4c8601ec8cu);
  EXPECT_EQ(HashOf("foobar"), 0x85944171f73967e8u);
}

TEST(Hash, NumbersAreAddedLowestByteFirst) {
  Fnv1a hash;
  hash.Add(std::uint32_t{0x6f6f66});  // "foo" and a zero byte
  EXPECT_EQ(hash.value(), HashOf(std::string_view("foo\0", 4)));
}

}  // namespace
}  // namespace strikeline
