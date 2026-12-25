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

// The header and the configuration, with which a file begins.
[[nodiscard]] std::vector<std::byte> MakeFileStart(std::string_view magic,
                                                   Program program,
                                                   std::uint64_t seed,
                                                   std::string_view commit,
                                                   std::string_view config);

// The same in a file, for as long as its bytes live. Nothing if the file does
// not begin that way.
struct FileStart {
  JournalHeader header;
  std::string_view config;
  std::span<const std::byte> rest;
};
[[nodiscard]] std::optional<FileStart> ReadFileStart(
    std::string_view magic, std::span<const std::byte> file);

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

  [[nodiscard]] const JournalHeader& header() const { return start_.header; }
  [[nodiscard]] std::string_view config() const { return start_.config; }
  [[nodiscard]] std::size_t size() const {
    return start_.rest.size() / sizeof(Record);
  }
  [[nodiscard]] Record operator[](std::size_t index) const;

 private:
  explicit JournalReader(const FileStart& start) : start_(start) {}

  FileStart start_;
};

// Of everything after the header, so that two runs can be compared although
// different builds made them. `file` must hold a header.
std::uint64_t HashJournal(std::span<const std::byte> file);

}  // namespace strikeline

#endif  // STRIKELINE_JOURNAL_JOURNAL_H_
