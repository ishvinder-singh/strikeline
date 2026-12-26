#ifndef STRIKELINE_LIVE_PATH_LINKS_H_
#define STRIKELINE_LIVE_PATH_LINKS_H_

#include <atomic>
#include <optional>

#include "base/ring.h"
#include "maker/path_messages.h"

namespace strikeline {

// Joins the hot path and the fit path, each in a thread of its own. No call
// ever waits for the other thread.
class PathLinks {
 public:
  static constexpr int kOwnOrders = 4'096;
  static constexpr int kSurfaces = 64;

  // For the thread of the hot path

  // Returns false if there is no room. Then the fit path fits nothing until a
  // later call has told it what is missing.
  bool SendOwnOrders(const OwnOrders& orders) {
    const bool has_room = own_orders_.TryPush(orders);
    // Pairs with the acquire in TakeOwnOrders: if nothing is missing any more,
    // these orders are in the ring.
    own_orders_missing_.store(!has_room, std::memory_order_release);
    return has_room;
  }
  // The answers that would have named some orders are lost. Until the next
  // SendOwnOrders, the fit path fits nothing.
  void LoseOwnOrders() {
    // Relaxed: the fit path reads nothing else because of it.
    own_orders_missing_.store(true, std::memory_order_relaxed);
  }
  // The newest surface that has arrived since the last call.
  std::optional<SurfaceUpdate> TakeSurface() {
    std::optional<SurfaceUpdate> newest;
    for (auto updates = surfaces_.Front(); !updates.empty();
         updates = surfaces_.Front()) {
      newest = updates.back();
      surfaces_.Pop(updates.size());
    }
    return newest;
  }

  // For the thread of the fit path

  // Without room, the update is lost, because the next one replaces it.
  void SendSurface(const SurfaceUpdate& update) {
    static_cast<void>(surfaces_.TryPush(update));
  }
  // Gives each range to `on_orders`. Returns whether others are missing.
  template <class OnOrders>
  [[nodiscard]] bool TakeOwnOrders(OnOrders on_orders) {
    // Asked before the ring is emptied, see SendOwnOrders.
    const bool are_missing =
        own_orders_missing_.load(std::memory_order_acquire);
    for (auto orders = own_orders_.Front(); !orders.empty();
         orders = own_orders_.Front()) {
      for (const OwnOrders& range : orders) on_orders(range);
      own_orders_.Pop(orders.size());
    }
    return are_missing;
  }

 private:
  Ring<OwnOrders> own_orders_{kOwnOrders};
  Ring<SurfaceUpdate> surfaces_{kSurfaces};
  // Until the first logon, after a loss until the next one, or without room
  std::atomic<bool> own_orders_missing_ = true;
};

}  // namespace strikeline

#endif  // STRIKELINE_LIVE_PATH_LINKS_H_
