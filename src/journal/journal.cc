#include "journal/journal.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <string_view>

#include "base/check.h"
#include "base/hash.h"
#include "journal/records.h"

namespace strikeline {

JournalWriter::JournalWriter(Program program, std::uint64_t seed,
                             std::string_view commit, std::string_view config)
    : bytes_(sizeof(JournalHeader) + config.size()) {
  JournalHeader header{
      .program = program,
      .config_length = static_cast<std::uint32_t>(config.size()),
      .seed = seed};
  std::ranges::copy(JournalHeader::kMagic, header.magic.begin());
  std::ranges::copy(commit.substr(0, header.commit.size()),
                    header.commit.begin());
  std::memcpy(bytes_.data(), &header, sizeof(header));
  std::ranges::copy(std::as_bytes(std::span(config)),
                    bytes_.begin() + sizeof(header));
}

void JournalWriter::Append(Record record) {
  const auto actor = static_cast<std::size_t>(record.actor) - 1;
  SL_CHECK(actor < kActorCount);
  record.number = ++counts_[actor];
  const auto bytes = std::as_bytes(std::span(&record, 1));
  bytes_.insert(bytes_.end(), bytes.begin(), bytes.end());
}

std::optional<JournalReader> JournalReader::Open(
    std::span<const std::byte> file) {
  JournalReader reader;
  JournalHeader& header = reader.header_;
  if (file.size() < sizeof(header)) return std::nullopt;
  std::memcpy(&header, file.data(), sizeof(header));
  const auto rest = file.subspan(sizeof(header));
  if (!std::ranges::equal(header.magic, JournalHeader::kMagic) ||
      header.version != JournalHeader::kVersion ||
      header.config_length > rest.size()) {
    return std::nullopt;
  }
  reader.config_ = rest.first(header.config_length);
  reader.records_ = rest.subspan(header.config_length);
  return reader;
}

std::string_view JournalReader::config() const {
  // The one cast that the standard allows: any object may be read as chars.
  return {reinterpret_cast<const char*>(config_.data()), config_.size()};
}

Record JournalReader::operator[](std::size_t index) const {
  SL_CHECK(index < size());
  Record record;
  std::memcpy(&record, records_.data() + index * sizeof(Record),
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
