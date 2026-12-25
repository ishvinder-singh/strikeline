#ifndef STRIKELINE_JOURNAL_JOURNAL_H_
#define STRIKELINE_JOURNAL_JOURNAL_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <type_traits>
#include <vector>

#include "journal/records.h"

namespace strikeline {

// Which program wrote a journal. Takes two bytes in a file.
// NOLINTNEXTLINE(performance-enum-size)
enum class Program : std::uint16_t { kSim = 1, kLiveWorld = 2, kLiveMaker = 3 };

// A journal file is this header, the configuration of the run as text, and then
// the records.
struct JournalHeader {
  static constexpr std::string_view kMagic = "SLJOURN1";
  static constexpr std::uint16_t kVersion = 1;
  // In the language of Python's module "struct".
  static constexpr std::string_view kFormat = "<8sHHIQ40s";

  std::array<char, 8> magic{};
  std::uint16_t version = kVersion;
  Program program{};
  std::uint32_t config_length = 0;
  std::uint64_t seed = 0;
  std::array<char, 40> commit{};  // of the source code, ends with zeros
};
static_assert(sizeof(JournalHeader) == 64 &&
              std::has_unique_object_representations_v<JournalHeader>);

// Builds a journal in memory. The program writes it to a file.
class JournalWriter {
 public:
  JournalWriter(Program program, std::uint64_t seed, std::string_view commit,
                std::string_view config);

  // Fills in the record's number.
  void Append(Record record);

  // The whole file.
  [[nodiscard]] std::span<const std::byte> bytes() const { return bytes_; }

 private:
  std::vector<std::byte> bytes_;
  std::array<std::uint32_t, kActorCount> counts_{};
};

// Reads a journal, for as long as the bytes of its file live.
class JournalReader {
 public:
  // Nothing if this is not the start of a journal. A file that ends within a
  // record is good: its last record is left out.
  static std::optional<JournalReader> Open(std::span<const std::byte> file);

  [[nodiscard]] const JournalHeader& header() const { return header_; }
  [[nodiscard]] std::string_view config() const;
  [[nodiscard]] std::size_t size() const {
    return records_.size() / sizeof(Record);
  }
  [[nodiscard]] Record operator[](std::size_t index) const;

 private:
  JournalReader() = default;

  JournalHeader header_;
  std::span<const std::byte> config_;
  std::span<const std::byte> records_;
};

// Of everything after the header, so that two runs can be compared although
// different builds made them. `file` must hold a header.
std::uint64_t HashJournal(std::span<const std::byte> file);

}  // namespace strikeline

#endif  // STRIKELINE_JOURNAL_JOURNAL_H_
