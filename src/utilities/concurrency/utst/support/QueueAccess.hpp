#ifndef APEX_UTILITIES_CONCURRENCY_UTST_SUPPORT_QUEUE_ACCESS_HPP
#define APEX_UTILITIES_CONCURRENCY_UTST_SUPPORT_QUEUE_ACCESS_HPP
/**
 * @file QueueAccess.hpp
 * @brief White-box access to a LockFreeQueue for regressions that need a producer stopped
 *        between the two halves of its push: the cell claimed, the element not stored.
 *
 * tryPush() claims a cell and stores into it with nothing in between that a test can hold, unless
 * the element's own assignment waits. An owner whose element type is fixed, such as a pool's task
 * item, has no such hook, so the state is built here from the queue's own two steps.
 */

#include "src/utilities/concurrency/inc/LockFreeQueue.hpp"

#include <atomic>
#include <cstddef>
#include <utility>

namespace apex {
namespace concurrency {

struct LockFreeQueueTestAccess {
  /// A cell claimed and not yet stored into. False when the ring was full or closed.
  struct Claim {
    void* cell{nullptr};
    std::size_t pos{0};
    explicit operator bool() const noexcept { return cell != nullptr; }
  };

  /// The first half of a push on `queue`.
  template <class T> static Claim claim(LockFreeQueue<T>& queue) {
    Claim claimed;
    claimed.cell = queue.claim(claimed.pos);
    return claimed;
  }

  /// The second half: store `value` into the claimed cell and release it, with the ordered
  /// publication.
  template <class T, class U>
  static void store(LockFreeQueue<T>& queue, const Claim& claimed, U&& value) {
    using Cell = typename LockFreeQueue<T>::Cell;
    queue.template store<std::memory_order_seq_cst>(*static_cast<Cell*>(claimed.cell), claimed.pos,
                                                    std::forward<U>(value));
  }
};

} // namespace concurrency
} // namespace apex

#endif // APEX_UTILITIES_CONCURRENCY_UTST_SUPPORT_QUEUE_ACCESS_HPP
