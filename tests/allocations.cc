#include "tests/allocations.h"

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <new>

#include "sim/core_scope.h"

namespace strikeline {

constinit std::uint64_t core_allocations = 0;
constinit thread_local std::uint64_t thread_allocations = 0;

namespace {

// These replace what smart pointers and containers use. They have a file of
// their own, because GCC warns if it can see them where they are called.
// NOLINTBEGIN(cppcoreguidelines-no-malloc,cppcoreguidelines-owning-memory)

void* Allocate(std::size_t size) noexcept {
  ++thread_allocations;
  if (core_is_running) ++core_allocations;
  return std::malloc(size == 0 ? 1 : size);
}

}  // namespace
}  // namespace strikeline

// The other forms call these, except for types with a large alignment, which
// only the rings have. AddressSanitizer has its own form with std::nothrow_t.
void* operator new(std::size_t size) {
  if (void* const memory = strikeline::Allocate(size)) return memory;
  throw std::bad_alloc();
}
void* operator new(std::size_t size, const std::nothrow_t& /*tag*/) noexcept {
  return strikeline::Allocate(size);
}
void operator delete(void* memory) noexcept { std::free(memory); }
void operator delete(void* memory, std::size_t /*size*/) noexcept {
  std::free(memory);
}
// NOLINTEND(cppcoreguidelines-no-malloc,cppcoreguidelines-owning-memory)
