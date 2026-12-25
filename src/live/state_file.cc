#include "live/state_file.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string>
#include <type_traits>

#include "exchange/exchange.h"
#include "live/file.h"
#include "protocol/order_messages.h"

namespace strikeline {
namespace {

enum class EntryKind : std::uint8_t { kEpoch = 1, kNumbers = 2, kFill = 3 };

struct Entry {
  EntryKind kind{};
  std::uint8_t zero = 0;
  std::uint16_t epoch = 0;
  std::uint32_t session_id = 0;
  std::uint32_t last_seq = 0;
  std::uint32_t zero2 = 0;
  Fill fill;
};
static_assert(std::has_unique_object_representations_v<Entry>);

void Append(const FileDescriptor& file, const Entry& entry) {
  if (file.is_open()) WriteAll(file, std::as_bytes(std::span(&entry, 1)));
}

}  // namespace

ExchangeState ReadExchangeState(std::span<const std::byte> file) {
  ExchangeState state;
  Exchange::KeptState& kept = state.kept;
  for (; file.size() >= sizeof(Entry); file = file.subspan(sizeof(Entry))) {
    Entry entry;
    std::memcpy(&entry, file.data(), sizeof(entry));
    switch (entry.kind) {
      case EntryKind::kEpoch:
        state.epoch = entry.epoch;
        break;
      case EntryKind::kNumbers:
        kept.session_id = entry.session_id;
        kept.last_seq = std::max(kept.last_seq, entry.last_seq);
        break;
      case EntryKind::kFill:
        kept.fills.push_back(entry.fill);
        kept.last_seq = std::max(kept.last_seq, entry.fill.header.seq);
        break;
    }
  }
  return state;
}

StateFile::StateFile(const std::string& path, std::uint16_t epoch) {
  if (path.empty()) return;
  file_ = OpenForWriting(path, OpenMode::kAppend);
  Append(file_, {.kind = EntryKind::kEpoch, .epoch = epoch, .fill = {}});
}

void StateFile::SaveFills(const Exchange::KeptState& kept) {
  for (; saved_fills_ < kept.fills.size(); ++saved_fills_) {
    Append(file_, {.kind = EntryKind::kFill, .fill = kept.fills[saved_fills_]});
  }
}

void StateFile::Save(const Exchange::KeptState& kept) {
  SaveFills(kept);
  Append(file_, {.kind = EntryKind::kNumbers,
                 .session_id = kept.session_id,
                 .last_seq = kept.last_seq,
                 .fill = {}});
}

}  // namespace strikeline
