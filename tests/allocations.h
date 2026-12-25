#ifndef STRIKELINE_TESTS_ALLOCATIONS_H_
#define STRIKELINE_TESTS_ALLOCATIONS_H_

#include <cstdint>

namespace strikeline {

// How often a program that links allocations.cc has asked for memory while
// core_is_running, see sim/core_scope.h.
extern constinit std::uint64_t core_allocations;

}  // namespace strikeline

#endif  // STRIKELINE_TESTS_ALLOCATIONS_H_
