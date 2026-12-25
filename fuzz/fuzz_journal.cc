#include <cstddef>
#include <cstdint>
#include <span>
#include <string>

#include "base/check.h"
#include "journal/journal.h"
#include "journal/records.h"

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data,
                                      std::size_t size);

// Any file is refused, or read without undefined behaviour.
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data,
                                      std::size_t size) {
  using namespace strikeline;  // NOLINT(google-build-using-namespace)
  const auto file = std::as_bytes(std::span(data, size));
  const auto reader = JournalReader::Open(file);
  if (!reader) return 0;
  SL_CHECK(sizeof(JournalHeader) + reader->config().size() +
               reader->size() * sizeof(Record) <=
           size);
  std::size_t length = std::string(reader->config()).size();
  for (std::size_t i = 0; i < reader->size(); ++i)
    length += Describe((*reader)[i]).size();
  SL_CHECK(length >= reader->config().size());
  return 0;
}
