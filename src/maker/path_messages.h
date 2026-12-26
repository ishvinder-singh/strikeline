#ifndef STRIKELINE_MAKER_PATH_MESSAGES_H_
#define STRIKELINE_MAKER_PATH_MESSAGES_H_

#include <array>

#include "base/time.h"
#include "base/types.h"
#include "pricing/contracts.h"
#include "pricing/vol_surface.h"

// What the two halves of the market maker tell each other.

namespace strikeline {

// FitPath tells HotPath the volatility of all options.
struct SurfaceUpdate {
  VolSurface surface;
  // When the curve of an expiry becomes too old to be trusted.
  std::array<TimeNs, kMaxExpiries> good_until = {kNever, kNever, kNever,
                                                 kNever};

  bool operator==(const SurfaceUpdate&) const = default;
};

// HotPath tells FitPath which orders in the options' book are its own: those
// from `first` to `last`. If FitPath was too slow for the messages, orders of
// others may be among them. The IDs ascend, also from one epoch to the next.
//
// An empty range follows each logon. It says that the exchange has deleted the
// orders of earlier sessions, also those of an earlier process, which this one
// does not know.
struct OwnOrders {
  OrderId first = 1;
  OrderId last = 0;

  [[nodiscard]] bool empty() const { return first > last; }
};

}  // namespace strikeline

#endif  // STRIKELINE_MAKER_PATH_MESSAGES_H_
