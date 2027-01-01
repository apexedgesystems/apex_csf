/**
 * @file SPSCQueue.tpp
 * @brief Template implementation for SPSCQueue<T>.
 *
 * Classic ring buffer with power-of-two capacity for fast index wrapping.
 * Head is written by producer, tail by consumer. Each observes the other
 * with acquire semantics to determine available space/data, and only when
 * its last observation no longer shows any.
 */

#include <cstddef>
#include <utility>

namespace apex {
namespace concurrency {

/* ----------------------------- SPSCQueue Methods ----------------------------- */

template <class T>
SPSCQueue<T>::SPSCQueue(std::size_t capacity, std::size_t firstIndex)
    : mask_(ringSlots(capacity) - 1), buffer_(mask_ + 1), head_(firstIndex), tailSeen_(firstIndex),
      tail_(firstIndex), headSeen_(firstIndex) {
  static_assert(std::is_default_constructible_v<T>, "T must be default-constructible");
  static_assert(offsetof(SPSCQueue, head_) % cache::CACHE_LINE_SIZE == 0 &&
                    offsetof(SPSCQueue, tail_) % cache::CACHE_LINE_SIZE == 0 &&
                    offsetof(SPSCQueue, tail_) > offsetof(SPSCQueue, head_),
                "each side's index starts a cache line of its own");
  static_assert(
      offsetof(SPSCQueue, tailSeen_) + sizeof(tailSeen_) <= offsetof(SPSCQueue, tail_) &&
          offsetof(SPSCQueue, tailSeen_) - offsetof(SPSCQueue, head_) < cache::CACHE_LINE_SIZE &&
          offsetof(SPSCQueue, headSeen_) - offsetof(SPSCQueue, tail_) < cache::CACHE_LINE_SIZE,
      "each side's view of the other index is on its own line");
}

template <class T> template <class U> bool SPSCQueue<T>::push(U&& value) noexcept {
  const std::size_t HEAD = head_.load(std::memory_order_relaxed);

  // Full when head - tail == capacity (all slots used). The last view of the
  // tail can only make the queue look fuller than it is, so it is refreshed
  // before the queue is called full.
  if (HEAD - tailSeen_ > mask_) {
    tailSeen_ = tail_.load(std::memory_order_acquire);
    if (HEAD - tailSeen_ > mask_) {
      return false;
    }
  }

  buffer_[HEAD & mask_] = std::forward<U>(value);
  head_.store(HEAD + 1, std::memory_order_release);
  return true;
}

template <class T> bool SPSCQueue<T>::tryPop(T& out) noexcept {
  const std::size_t TAIL = tail_.load(std::memory_order_relaxed);

  // Empty when tail equals head. The last view of the head can only hide
  // items pushed since, so it is refreshed before the queue is called empty.
  if (TAIL == headSeen_) {
    headSeen_ = head_.load(std::memory_order_acquire);
    if (TAIL == headSeen_) {
      return false;
    }
  }

  out = std::move(buffer_[TAIL & mask_]);
  tail_.store(TAIL + 1, std::memory_order_release);
  return true;
}

template <class T> bool SPSCQueue<T>::empty() const noexcept {
  return tail_.load(std::memory_order_acquire) == head_.load(std::memory_order_acquire);
}

template <class T> std::size_t SPSCQueue<T>::sizeApprox() const noexcept {
  const std::size_t HEAD = head_.load(std::memory_order_acquire);
  const std::size_t TAIL = tail_.load(std::memory_order_acquire);

  // The two loads are not atomic together: the consumer can move the tail past the head read
  // above. ringOccupancy() reports zero for such a pair.
  return ringOccupancy(HEAD, TAIL, mask_ + 1);
}

} // namespace concurrency
} // namespace apex
