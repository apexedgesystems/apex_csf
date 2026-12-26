#ifndef APEX_UTILITIES_CONCURRENCY_LOCK_FREE_QUEUE_HPP
#define APEX_UTILITIES_CONCURRENCY_LOCK_FREE_QUEUE_HPP
/**
 * @file LockFreeQueue.hpp
 * @brief Bounded lock-free MPMC queue using Vyukov's ring buffer algorithm.
 *
 * Design goals:
 *  - Multiple producers / multiple consumers (MPMC).
 *  - Fixed capacity, non-blocking tryPush/tryPop API.
 *  - No heap allocation after construction.
 *  - Calls never wait: tryPush and tryPop return without blocking on another
 *    thread. One call has no retry bound while others compete for the same
 *    cursor.
 *
 * Held cells:
 *  A call claims its cell by advancing a cursor and releases it by storing the
 *  cell's sequence number, with the element's assignment in between. A cell
 *  claimed and not yet released is held. While a consumer holds a cell,
 *  tryPush reports full once the producer cursor has come round to that cell,
 *  however few elements are unread. While a producer holds a cell, tryPop
 *  reports empty at that cell, whatever was published behind it. Both last
 *  until the holding thread runs again, so a thread descheduled inside a call
 *  can keep every other thread from passing its cell. The calls never wait,
 *  but the ring is not lock-free in the strict sense: no push or pop is
 *  certain to succeed while one thread is stopped inside a call. A caller
 *  that must not lose an element on a false return tries again; even a ring
 *  whose users never offer more than capacity() elements can refuse a push
 *  this way.
 *
 * Closing:
 *  close() ends the producers' side in one atomic step on the producer
 *  cursor. A push either claimed its cell before the close, and then stores
 *  its element as usual, or is refused from then on. The consumers go on
 *  until drained() says every claimed cell has been taken. An owner that
 *  must hand over everything that was accepted needs no count of the
 *  producers in flight: the cursor's value at the close is that count.
 *
 * Requirements:
 *  - Capacity >= 2 (rounded up to power-of-two internally for performance).
 *  - T must be default-constructible and move-assignable: every cell holds a T from
 *    construction, and a push assigns into it.
 */

#include "src/utilities/compatibility/inc/compat_attributes.hpp"
#include "src/utilities/concurrency/inc/Cache.hpp"
#include "src/utilities/concurrency/inc/RingIndex.hpp"
#include "src/utilities/concurrency/inc/RingStorage.hpp"

#include <atomic>
#include <cstddef>
#include <type_traits>
#include <utility>

namespace apex {
namespace concurrency {

/* ----------------------------- LockFreeQueue ----------------------------- */

/**
 * @class LockFreeQueue
 * @tparam T Value type stored in the queue.
 *
 * Memory ordering follows Dmitry Vyukov's MPMC algorithm with per-cell
 * sequence counters gating producer/consumer progress.
 */
template <class T> class LockFreeQueue {
  static_assert(std::is_move_assignable_v<T>, "T must be move-assignable");

public:
  /**
   * @brief Construct a queue with fixed capacity.
   * @param capacity Minimum queue size (rounded up to power-of-two, minimum 2).
   * @throws std::bad_array_new_length when the ring cannot be sized for `capacity`,
   *         std::bad_alloc when its allocation fails, and whatever T's default constructor
   *         throws; nothing is left allocated.
   * @note NOT RT-safe: Allocates buffer storage.
   */
  explicit LockFreeQueue(std::size_t capacity) : LockFreeQueue(capacity, 0) {}

  /**
   * @brief Destructor releases internal storage.
   * @note NOT RT-safe: Deallocates buffer.
   */
  ~LockFreeQueue() = default;

  // Non-copyable / non-movable (owns raw storage).
  LockFreeQueue(const LockFreeQueue&) = delete;
  LockFreeQueue& operator=(const LockFreeQueue&) = delete;
  LockFreeQueue(LockFreeQueue&&) = delete;
  LockFreeQueue& operator=(LockFreeQueue&&) = delete;

  /**
   * @brief Try to push a copy of value.
   * @param value Value to copy into the queue.
   * @return True if pushed. False if the queue is full, or if a consumer still holds the cell at
   *         the producer cursor (see "Held cells" above); value is then untouched.
   * @note RT-DEPENDS: no allocation, lock or syscall, and no wait on another
   *       thread. The compare-and-swap loop has no per-caller retry bound: a
   *       competing producer, or a spurious failure of the weak exchange,
   *       sends the call round again. Also depends on T's copy assignment,
   *       which runs inside the call, and on a lock-free
   *       std::atomic<std::size_t>.
   */
  [[nodiscard]] bool tryPush(const T& value) noexcept {
    return push<std::memory_order_release>(value);
  }

  /**
   * @brief Try to push a moved value.
   * @param value Value to move into the queue.
   * @return True if pushed. False as for tryPush(const T&); value is then not moved from.
   * @note RT-DEPENDS: as tryPush(const T&), with T's move assignment.
   */
  [[nodiscard]] bool tryPush(T&& value) noexcept {
    return push<std::memory_order_release>(std::move(value));
  }

  /**
   * @brief tryPush(T&&) with a sequentially consistent publication.
   * @param value Value to move into the queue.
   * @return As tryPush(T&&).
   *
   * For a producer that publishes and then reads another atomic to decide whether a consumer
   * needs waking. With both of the producer's steps and both of the consumer's (announce, then
   * tryPop()) sequentially consistent, either the producer sees the announcement or the
   * consumer's tryPop() sees the element.
   * @note RT-DEPENDS: as tryPush(T&&). The publication is a full barrier on the targets where a
   *       release store is not one.
   */
  [[nodiscard]] bool tryPushOrdered(T&& value) noexcept {
    return push<std::memory_order_seq_cst>(std::move(value));
  }

  /**
   * @brief Try to pop a value from the queue.
   * @param out Output parameter receiving the popped value.
   * @return True if popped. False if the queue is empty, or if a producer still holds the cell at
   *         the consumer cursor (see "Held cells" above); out is then untouched.
   * @note RT-DEPENDS: no allocation, lock or syscall, and no wait on another
   *       thread. The compare-and-swap loop has no per-caller retry bound: a
   *       competing consumer, or a spurious failure of the weak exchange,
   *       sends the call round again. Also depends on T's move assignment,
   *       which runs inside the call, and on a lock-free
   *       std::atomic<std::size_t>.
   */
  [[nodiscard]] bool tryPop(T& out) noexcept;

  /**
   * @brief tryPop() for a queue that one thread at a time consumes.
   * @param out Output parameter receiving the popped value.
   * @return As tryPop().
   *
   * A consumer that has no rival needs no exchange on the consumer cursor: it reads the
   * cursor, takes the element and stores the cursor. The producers' side is unchanged, so any
   * number of threads may push.
   * @pre No other thread is inside tryPop() or this call on the same queue. Two consumers at
   *      once, of which one uses this call, can take the same element.
   * @note RT-safe when T's move assignment is: no loop, no exchange, no allocation, lock or
   *       syscall.
   */
  [[nodiscard]] bool tryPopSoleConsumer(T& out) noexcept;

  /**
   * @brief Close the queue to producers.
   * @return True for the call that closed it, false when a close had begun already.
   *
   * The producer cursor moves ahead by CLOSE_JUMP in one read-modify-write. A push whose
   * exchange on the cursor came first has claimed its cell and stores its element as usual; any
   * other push finds the cursor moved, and the cell the cursor now names has a sequence number
   * that far behind it, which a push reads as a full ring: tryPush() returns false from here
   * on. Elements already pushed stay for the consumers.
   * @note RT-DEPENDS: two atomic read-modify-writes, no loop in the source; each is bounded
   *       where the target bounds a single atomic update.
   * @note A caller that returns false may be ahead of the closing call: closed() and drained()
   *       turn true when that call has finished.
   */
  bool close() noexcept {
    if (closing_.exchange(true, std::memory_order_acq_rel)) {
      return false;
    }
    closedHead_ = head_.fetch_add(CLOSE_JUMP, std::memory_order_acq_rel);
    closed_.store(true, std::memory_order_release);
    return true;
  }

  /**
   * @brief Whether close() has completed.
   * @note RT-safe: one atomic load.
   */
  [[nodiscard]] bool closed() const noexcept { return closed_.load(std::memory_order_acquire); }

  /**
   * @brief After close(): whether every element pushed has been taken.
   * @return True when the consumers have claimed every cell a producer claimed before the
   *         close; false before close() has completed. A push that claimed its cell and has
   *         not stored its element yet keeps this false, and tryPop() refuses until it has.
   * @note RT-safe: two atomic loads.
   * @note A consumer claims a cell before it moves the element out: true says no element is
   *       left to take, not that every consumer has finished with the one it took.
   */
  [[nodiscard]] bool drained() const noexcept {
    return closed() && tail_.load(std::memory_order_acquire) == closedHead_;
  }

  /**
   * @brief Get the fixed capacity of the queue.
   * @return Capacity in elements (power-of-two).
   * @note RT-safe: Returns stored value.
   */
  [[nodiscard]] std::size_t capacity() const noexcept { return mask_ + 1; }

  /**
   * @brief Get an estimate of the queue's occupancy.
   * @return The distance between the consumer and producer cursors, never more than capacity().
   *         It is the element count when no push or pop is in progress.
   * @note RT-safe: Two atomic loads.
   * @note A cursor moves when an operation claims its cell, before the element is stored or
   *       taken, so the estimate counts operations in flight: a result above zero does not
   *       promise that tryPop() succeeds. The two cursor reads are also not one instant: a
   *       consumer can pass the head already read, and that pair gives zero.
   * @note After close() the producers' side is read from the cursor's value at the close.
   */
  [[nodiscard]] std::size_t sizeApprox() const noexcept {
    const std::size_t HEAD = closed() ? closedHead_ : head_.load(std::memory_order_relaxed);
    const std::size_t TAIL = tail_.load(std::memory_order_relaxed);
    return ringOccupancy(HEAD, TAIL, mask_ + 1);
  }

protected:
  /**
   * @brief Construct a queue whose two cursors both start at firstIndex.
   * @param capacity Minimum queue size (rounded up to power-of-two, minimum 2).
   * @param firstIndex Starting value of the producer and consumer cursors.
   *
   * The cursors and the per-cell sequence numbers run freely and wrap at the width of
   * std::size_t. A queue started just below that width reaches the wrap within a few operations,
   * which is how the index arithmetic is tested.
   * @note NOT RT-safe: Allocates buffer storage.
   */
  LockFreeQueue(std::size_t capacity, std::size_t firstIndex);

private:
  /// White-box access for the regressions in utst/ that hold a cell between its claim and its
  /// store, here and in the owners of a queue.
  friend struct LockFreeQueueTestAccess;

  /// One slot of the ring, a whole number of cache lines.
  struct alignas(cache::CACHE_LINE_SIZE) Cell {
    explicit Cell(std::size_t firstSequence) : sequence(firstSequence), data() {}

    std::atomic<std::size_t> sequence; ///< Per-slot sequence counter.
    T data;                            ///< Stored value.
  };

  /// The one push: claims a cell, then stores `value` into it as the value category it arrived
  /// with and releases the cell with a store of order `Publish`. The order is a template
  /// argument so that each caller's store is built for its own order whether or not the push
  /// is inlined: an order that arrives as a function argument is built as the strongest one.
  template <std::memory_order Publish, class U> [[nodiscard]] bool push(U&& value) noexcept;

  /// First half of a push: claims the cell at the producer cursor. Returns the cell and sets
  /// `pos` to its position, or returns nullptr when the ring is full or closed. Built into
  /// each push, so that a push is one loop with no call in it.
  [[nodiscard]] COMPAT_ALWAYS_INLINE Cell* claim(std::size_t& pos) noexcept;

  /// Second half of a push: stores the element and releases the cell to the consumers.
  template <std::memory_order Publish, class U> void store(Cell& cell, std::size_t pos, U&& value) {
    cell.data = std::forward<U>(value);
    cell.sequence.store(pos + 1, Publish);
  }

  /// How far close() moves the producer cursor: a multiple of every capacity, so the cursor
  /// still names the cell it named, and a quarter of the index range, so that cell's sequence
  /// number reads as far behind the cursor whatever the ring holds.
  static constexpr std::size_t CLOSE_JUMP = std::size_t{1} << (sizeof(std::size_t) * 8 - 2);

  std::size_t mask_;                 ///< capacity - 1 for fast modulo.
  RingStorage<Cell> buffer_;         ///< Ring storage.
  std::size_t closedHead_{0};        ///< The producer cursor at close(); read once closed_ is set.
  std::atomic<bool> closing_{false}; ///< A close() has begun.
  std::atomic<bool> closed_{false};  ///< close() has completed.
  alignas(cache::CACHE_LINE_SIZE) std::atomic<std::size_t> head_; ///< Producer cursor.
  alignas(cache::CACHE_LINE_SIZE) std::atomic<std::size_t> tail_; ///< Consumer cursor.
};

} // namespace concurrency
} // namespace apex

#include "src/utilities/concurrency/src/LockFreeQueue.tpp"

#endif // APEX_UTILITIES_CONCURRENCY_LOCK_FREE_QUEUE_HPP
