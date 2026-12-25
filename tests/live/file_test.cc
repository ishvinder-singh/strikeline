#include "live/file.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <span>
#include <string>
#include <string_view>
#include <system_error>

namespace strikeline {
namespace {

std::string WriteFile(std::string_view content) {
  const std::string path =
      testing::TempDir() +
      testing::UnitTest::GetInstance()->current_test_info()->name();
  WriteAll(OpenForWriting(path, OpenMode::kReplace),
           std::as_bytes(std::span(content)));
  return path;
}

TEST(MappedFile, HasTheContentOfTheFile) {
  // More than one page of memory.
  std::string content(100'000, 'x');
  content.back() = 'y';
  const MappedFile file(WriteFile(content));
  EXPECT_TRUE(
      std::ranges::equal(file.bytes(), std::as_bytes(std::span(content))));
}

TEST(MappedFile, MayBeEmpty) {
  EXPECT_TRUE(MappedFile(WriteFile("")).bytes().empty());
}

TEST(MappedFile, ThrowsWithoutAFile) {
  EXPECT_THROW(MappedFile(testing::TempDir() + "no_such_file"),
               std::system_error);
}

}  // namespace
}  // namespace strikeline
