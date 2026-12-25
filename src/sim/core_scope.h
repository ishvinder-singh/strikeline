#ifndef STRIKELINE_SIM_CORE_SCOPE_H_
#define STRIKELINE_SIM_CORE_SCOPE_H_

#include <utility>

namespace strikeline {

// Whether the simulator is inside a call to a core library. Those must not
// allocate memory after the start, and a test counts allocations while this is
// true.
constinit inline bool core_is_running = false;

// Says for its lifetime whether a core library runs.
class [[nodiscard]] CoreScope {
 public:
  explicit CoreScope(bool is_core)
      : before_(std::exchange(core_is_running, is_core)) {}
  CoreScope(const CoreScope&) = delete;
  CoreScope& operator=(const CoreScope&) = delete;
  ~CoreScope() { core_is_running = before_; }

 private:
  bool before_;
};

}  // namespace strikeline

#endif  // STRIKELINE_SIM_CORE_SCOPE_H_
