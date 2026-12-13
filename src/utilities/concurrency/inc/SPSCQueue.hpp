#ifndef APEX_UTILITIES_CONCURRENCY_SPSC_QUEUE_HPP
#define APEX_UTILITIES_CONCURRENCY_SPSC_QUEUE_HPP
/**
 * @file SPSCQueue.hpp
 * @brief Lock-free single-producer single-consumer bounded queue.
 *
 * Design goals:
 *  - Single producer, single consumer (no contention).
 *  - Fixed capacity, non-blocking tryPush/tryPop API.
 *  - No heap allocation after construction.
 *  - Minimal cache-line bouncing: each side's index is on its own line,
 *    beside that side's last view of the other index.
 *
 * Requirements:
 *  - Capacity >= 2 (rounded up to power-of-two internally).
 *  - T must be default-constructible and move-assignable: every slot holds a T from
 *    construction, and a push assigns into it.
 *  - Only ONE thread may call tryPush, only ONE thread may call tryPop.
 */

#include "src/utilities/concurrency/inc/Cache.hpp"
#include "src/utilities/concurrency/inc/RingIndex.hpp"
#include "src/utilities/concurrency/inc/RingStorage.hpp"

#include <atomic>
#include <cstddef>
#include <type_traits>
#include <utility>

namespace apex {
namespace concurrency {

/* ----------------------------- SPSCQueue ----------------------------- */

/**
 * @class SPSCQueue
 * @tparam T Value type stored in the queue.
 *
 * Uses a classic ring buffer with separated head (producer) and tail (consumer)
 * pointers. Each pointer is cache-line aligned to prevent false sharing.
 *
 * Each side keeps its last view of the other side's index and reads the real
 * one only when that view says the queue is full (producer) or empty
 * (consumer). The view only ever understates the room or the items there
 * are, so acting on it is safe, and with a backlog in the queue neither
 * side touches the other's line.
 *
 * @note Thread safety: Exactly one producer thread and one consumer thread.
 */
template <class T> class SPSCQueue {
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
  explicit SPSCQueue(std::size_t capacity) : SPSCQueue(capacity, 0) {}

  /**
   * @brief Destructor releases internal storage.
   * @note NOT RT-safe: Deallocates buffer.
   */
  ~SPSCQueue() = default;

  // Non-copyable / non-movable (owns raw storage).
  SPSCQueue(const SPSCQueue&) = delete;
  SPSCQueue& operator=(const SPSCQueue&) = delete;
  SPSCQueue(SPSCQueue&&) = delete;
  SPSCQueue& operator=(SPSCQueue&&) = delete;

  /**
   * @brief Try to push a copy of value (producer only).
   * @param value Value to copy into the queue.
   * @return True if pushed, false if queue is full.
   * @note RT-safe when T's copy assignment is: no lock, no loop and no
   *       atomic read-modify-write. One atomic load and store, one more load
   *       when the queue looks full.
   */
  [[nodiscard]] bool tryPush(const T& value) noexcept { return push(value); }

  /**
   * @brief Try to push a moved value (producer only).
   * @param value Value to move into the queue.
   * @return True if pushed, false if queue is full.
   * @note RT-safe when T's move assignment is: as the copying overload.
   */
  [[nodiscard]] bool tryPush(T&& value) noexcept { return push(std::move(value)); }

  /**
   * @brief Try to pop a value from the queue (consumer only).
   * @param out Output parameter receiving the popped value.
   * @return True if popped, false if queue is empty.
   * @note RT-safe when T's move assignment is: no lock, no loop and no
   *       atomic read-modify-write. One atomic load and store, one more load
   *       when the queue looks empty.
   */
  [[nodiscard]] bool tryPop(T& out) noexcept;

  /**
   * @brief Check if queue is empty (consumer only, approximate).
   * @return True if queue appears empty.
   * @note RT-safe: Two atomic loads.
   */
  [[nodiscard]] bool empty() const noexcept;

  /**
   * @brief Get the fixed capacity of the queue.
   * @return Capacity in elements (power-of-two).
   * @note RT-safe: Returns stored value.
   */
  [[nodiscard]] std::size_t capacity() const noexcept { return mask_ + 1; }

  /**
   * @brief Get approximate number of elements in queue.
   * @return Approximate element count (may be stale), never more than capacity().
   * @note RT-safe: Two atomic loads, result may be approximate.
   * @note Callable from any thread. The two index reads are not one instant: a reader that is
   *       neither the producer nor the consumer can pair a head with a later tail, and gets zero
   *       for a pair that no state of the queue could have produced.
   */
  [[nodiscard]] std::size_t sizeApprox() const noexcept;

protected:
  /**
   * @brief Construct a queue whose two indices both start at firstIndex.
   * @param capacity Minimum queue size (rounded up to power-of-two, minimum 2).
   * @param firstIndex Starting value of the head and tail indices.
   *
   * The indices run freely and wrap at the width of std::size_t. A queue started just below that
   * width reaches the wrap within a few operations, which is how the index arithmetic is tested.
   * @note NOT RT-safe: Allocates buffer storage.
   */
  SPSCQueue(std::size_t capacity, std::size_t firstIndex);

private:
  /// The one push: assigns `value` into the slot as the value category it arrived with.
  template <class U> [[nodiscard]] bool push(U&& value) noexcept;

  std::size_t mask_;      ///< capacity - 1 for fast modulo.
  RingStorage<T> buffer_; ///< Ring storage.

  // The producer's line: its index and its last view of the consumer's.
  alignas(cache::CACHE_LINE_SIZE) std::atomic<std::size_t> head_; ///< Producer write position.
  std::size_t tailSeen_; ///< tail_ as the producer last read it; never ahead of tail_.

  // The consumer's line: its index and its last view of the producer's.
  alignas(cache::CACHE_LINE_SIZE) std::atomic<std::size_t> tail_; ///< Consumer read position.
  std::size_t headSeen_; ///< head_ as the consumer last read it; never ahead of head_.
};

} // namespace concurrency
} // namespace apex

#include "src/utilities/concurrency/src/SPSCQueue.tpp"

#endif // APEX_UTILITIES_CONCURRENCY_SPSC_QUEUE_HPP
