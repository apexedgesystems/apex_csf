/**
 * @file LockFreeQueue.tpp
 * @brief Template implementation for LockFreeQueue<T>.
 *
 * Uses placement new for cells to initialize sequence counters as required
 * by Vyukov's algorithm. Destruction mirrors construction order.
 *
 * Optimization: Uses bitwise AND instead of modulo for index wrapping
 * (requires power-of-two capacity).
 */

#include <cstddef>
#include <cstdint>
#include <new>
#include <utility>

namespace apex {
namespace concurrency {

/* ----------------------------- LockFreeQueue Methods ----------------------------- */

// Each cell starts with the sequence number of the first cursor position that lands on it: the
// one value in [firstIndex, firstIndex + slots) whose low bits are the cell's index.
template <class T>
LockFreeQueue<T>::LockFreeQueue(std::size_t capacity, std::size_t firstIndex)
    : mask_(ringSlots(capacity) - 1),
      buffer_(mask_ + 1,
              [this, firstIndex](void* where, std::size_t i) {
                ::new (where) Cell(firstIndex + ((i - firstIndex) & mask_));
              }),
      head_(firstIndex), tail_(firstIndex) {
  static_assert(std::is_default_constructible_v<T>, "T must be default-constructible");
  static_assert(sizeof(Cell) % cache::CACHE_LINE_SIZE == 0 &&
                    alignof(Cell) % cache::CACHE_LINE_SIZE == 0,
                "a cell is a whole number of cache lines");
  static_assert(offsetof(LockFreeQueue, head_) % cache::CACHE_LINE_SIZE == 0 &&
                    offsetof(LockFreeQueue, tail_) % cache::CACHE_LINE_SIZE == 0 &&
                    offsetof(LockFreeQueue, tail_) > offsetof(LockFreeQueue, head_),
                "each cursor starts a cache line of its own");
}

template <class T>
typename LockFreeQueue<T>::Cell* LockFreeQueue<T>::claim(std::size_t& pos) noexcept {
  pos = head_.load(std::memory_order_relaxed);
  for (;;) {
    Cell* const CELL = &buffer_[pos & mask_];
    const std::size_t SEQ = CELL->sequence.load(std::memory_order_acquire);
    // The distance from this cursor position to the cell's sequence number, in the indices'
    // modular arithmetic: zero when the cell is free for this position, negative when the ring
    // is full or closed, positive when another producer has taken the position.
    const auto AHEAD = static_cast<std::intptr_t>(SEQ - pos);
    if (AHEAD == 0) {
      if (head_.compare_exchange_weak(pos, pos + 1, std::memory_order_relaxed)) {
        return CELL; // This producer owns the cell.
      }
    } else if (AHEAD < 0) {
      return nullptr;
    } else {
      pos = head_.load(std::memory_order_relaxed);
    }
  }
}

template <class T>
template <std::memory_order Publish, class U>
bool LockFreeQueue<T>::push(U&& value) noexcept {
  std::size_t pos = 0;
  Cell* const CELL = claim(pos);
  if (CELL == nullptr) {
    return false;
  }
  store<Publish>(*CELL, pos, std::forward<U>(value));
  return true;
}

template <class T> bool LockFreeQueue<T>::tryPop(T& out) noexcept {
  Cell* cell;
  std::size_t pos = tail_.load(std::memory_order_relaxed);
  for (;;) {
    cell = &buffer_[pos & mask_];
    // Sequentially consistent, so that a consumer's look at the ring is ordered against a
    // publication made with tryPushOrdered(); for a plain tryPush() it acts as an acquire.
    const std::size_t SEQ = cell->sequence.load(std::memory_order_seq_cst);
    // Zero when the cell holds the element for this position, negative when the ring is empty,
    // positive when another consumer has taken the position.
    const auto AHEAD = static_cast<std::intptr_t>(SEQ - (pos + 1));
    if (AHEAD == 0) {
      if (tail_.compare_exchange_weak(pos, pos + 1, std::memory_order_relaxed)) {
        break; // This consumer owns the cell.
      }
    } else if (AHEAD < 0) {
      return false; // Empty.
    } else {
      pos = tail_.load(std::memory_order_relaxed);
    }
  }
  out = std::move(cell->data);
  cell->sequence.store(pos + (mask_ + 1), std::memory_order_release);
  return true;
}

template <class T> bool LockFreeQueue<T>::tryPopSoleConsumer(T& out) noexcept {
  const std::size_t POS = tail_.load(std::memory_order_relaxed);
  Cell& cell = buffer_[POS & mask_];
  // As in tryPop(): the cell holds this position's element when its sequence number is one
  // past the position, and the read is ordered against a tryPushOrdered() publication.
  if (cell.sequence.load(std::memory_order_seq_cst) != POS + 1) {
    return false; // Empty, or a producer still holds the cell.
  }
  // No rival can have moved the cursor since it was read. The store is a release so that
  // drained() and sizeApprox() on other threads read a cursor that is never ahead of the cell.
  tail_.store(POS + 1, std::memory_order_release);
  out = std::move(cell.data);
  cell.sequence.store(POS + (mask_ + 1), std::memory_order_release);
  return true;
}

} // namespace concurrency
} // namespace apex
