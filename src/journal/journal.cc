#include "journal/journal.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include "base/check.h"
#include "base/hash.h"
#include "journal/records.h"

namespace strikeline {

std::vector<std::byte> MakeFileStart(std::string_view magic, Program program,
                                     std::uint64_t seed,
                                     std::string_view commit,
                                     std::string_view config) {
  JournalHeader header{
      .program = program,
      .config_length = static_cast<std::uint32_t>(config.size()),
      .seed = seed};
  std::ranges::copy(magic, header.magic.begin());
  std::ranges::copy(commit.substr(0, header.commit.size()),
                    header.commit.begin());
  std::vector<std::byte> bytes(sizeof(header) + config.size());
  std::memcpy(bytes.data(), &header, sizeof(header));
  std::ranges::copy(std::as_bytes(std::span(config)),
                    bytes.begin() + sizeof(header));
  return bytes;
}

std::optional<FileStart> ReadFileStart(std::string_view magic,
                                       std::span<const std::byte> file) {
  FileStart start;
  JournalHeader& header = start.header;
  if (file.size() < sizeof(header)) return std::nullopt;
  std::memcpy(&header, file.data(), sizeof(header));
  const auto rest = file.subspan(sizeof(header));
  if (!std::ranges::equal(header.magic, magic) ||
      header.version != JournalHeader::kVersion ||
      header.config_length > rest.size()) {
    return std::nullopt;
  }
  // The one cast that the standard allows: any object may be read as chars.
  start.config = {reinterpret_cast<const char*>(rest.data()),
                  header.config_length};
  start.rest = rest.subspan(header.config_length);
  return start;
}

JournalWriter::JournalWriter(Program program, std::uint64_t seed,
                             std::string_view commit, std::string_view config)
    : bytes_(MakeFileStart(JournalHeader::kMagic, program, seed, commit,
                           config)) {}

void JournalWriter::Append(Record record) {
  const auto actor = static_cast<std::size_t>(record.actor) - 1;
  SL_CHECK(actor < kActorCount);
  record.number = ++counts_[actor];
  const auto bytes = std::as_bytes(std::span(&record, 1));
  bytes_.insert(bytes_.end(), bytes.begin(), bytes.end());
}

std::optional<JournalReader> JournalReader::Open(
    std::span<const std::byte> file) {
  const auto start = ReadFileStart(JournalHeader::kMagic, file);
  if (!start) return std::nullopt;
  return JournalReader(*start);
}

Record JournalReader::operator[](std::size_t index) const {
  SL_CHECK(index < size());
  Record record;
  std::memcpy(&record, start_.rest.data() + index * sizeof(Record),
              sizeof(Record));
  return record;
}

std::uint64_t HashJournal(std::span<const std::byte> file) {
  SL_CHECK(file.size() >= sizeof(JournalHeader));
  Fnv1a hash;
  hash.Add(file.subspan(sizeof(JournalHeader)));
  return hash.value();
}

}  // namespace strikeline
