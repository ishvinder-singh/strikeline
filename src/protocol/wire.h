#ifndef STRIKELINE_PROTOCOL_WIRE_H_
#define STRIKELINE_PROTOCOL_WIRE_H_

#include <cstddef>
#include <cstring>
#include <span>
#include <type_traits>

#include "base/check.h"
#include "base/hash.h"  // asserts that this machine is little-endian

namespace strikeline {

// True if the memory of a T is its wire format: this many bytes, none of them
// padding.
template <class T, std::size_t kSize>
inline constexpr bool kIsWireFormat =
    sizeof(T) == kSize && std::is_trivially_copyable_v<T> &&
    std::has_unique_object_representations_v<T>;

// Copies a T from the start of `bytes`, which must hold at least one.
template <class T>
T Load(std::span<const std::byte> bytes) {
  static_assert(kIsWireFormat<T, sizeof(T)>);
  SL_DCHECK(bytes.size() >= sizeof(T));
  T value;
  std::memcpy(&value, bytes.data(), sizeof(T));
  return value;
}

// The bytes of `value`, for as long as it lives.
template <class T>
std::span<const std::byte> AsBytes(const T& value) {
  static_assert(kIsWireFormat<T, sizeof(T)>);
  return std::as_bytes(std::span(&value, 1));
}

}  // namespace strikeline

#endif  // STRIKELINE_PROTOCOL_WIRE_H_
