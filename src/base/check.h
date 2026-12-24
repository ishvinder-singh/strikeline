#ifndef STRIKELINE_BASE_CHECK_H_
#define STRIKELINE_BASE_CHECK_H_

namespace strikeline {
[[noreturn, gnu::cold]] void CheckFailed(const char* condition,
                                         const char* file, int line);
}  // namespace strikeline

// For errors in this program, never for bad input. SL_CHECK stays in release
// builds; SL_DCHECK is for hot paths.
#define SL_CHECK(condition)                                      \
  do {                                                           \
    if (!(condition)) [[unlikely]] {                             \
      ::strikeline::CheckFailed(#condition, __FILE__, __LINE__); \
    }                                                            \
  } while (false)

#ifdef NDEBUG
#define SL_DCHECK(condition) static_cast<void>(sizeof(!(condition)))
#else
#define SL_DCHECK(condition) SL_CHECK(condition)
#endif

#endif  // STRIKELINE_BASE_CHECK_H_
