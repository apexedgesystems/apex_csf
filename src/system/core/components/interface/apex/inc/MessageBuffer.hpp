#ifndef APEX_SYSTEM_CORE_INTERFACE_MESSAGE_BUFFER_HPP
#define APEX_SYSTEM_CORE_INTERFACE_MESSAGE_BUFFER_HPP
/**
 * @file MessageBuffer.hpp
 * @brief Zero-copy message buffer for internal bus messaging.
 *
 * Design:
 *   - Protocol-agnostic internal bus message format
 *   - Stores payload only; routing metadata in struct fields
 *   - APROTO encoding/decoding happens at the external boundary (Interface)
 *   - Allocated from BufferPool, passed as pointers (zero-copy queues)
 *   - Ownership transfer pattern: allocate -> queue -> process -> release
 *
 * RT-Safety:
 *   - Acquiring from and releasing to the pool: as BufferPool states for acquire() and
 *     release() (BufferPool.hpp, RT-Safety)
 *   - Reading and writing a held buffer's fields takes no lock: one holder writes it, and the
 *     recipients of a multicast buffer only read it
 *   - addRef() is one atomic update, bounded where the target bounds it (BufferPool.hpp,
 *     Atomic updates)
 */

#include <cstddef>
#include <cstdint>

#include <atomic>

namespace system_core {
namespace interface {

/* ----------------------------- MessageBuffer ----------------------------- */

/**
 * @struct MessageBuffer
 * @brief Protocol-agnostic buffer for internal bus messages.
 *
 * Stores payload data only. Routing metadata (fullUid, opcode, sequence)
 * lives in struct fields, not serialized into data[]. APROTO or other
 * protocol encoding is applied at the external boundary by the Interface.
 *
 * Lifecycle:
 *   1. Allocate from BufferPool (acquire)
 *   2. Write payload into data[], set metadata fields
 *   3. Pass ownership via pointer (queue push)
 *   4. Receiver reads metadata + payload directly
 *   5. Receiver releases back to pool
 *
 * Ownership Rules:
 *   - One holder at a time (pool, queue, or component), except a multicast buffer: each
 *     recipient holds a reference to the one buffer and only reads it
 *   - Owner is responsible for release (except during transfer): BufferPool::release() is
 *     how a holder gives up its reference, the last one included
 *   - Never access buffer after releasing
 *
 * Safety:
 *   - Always check nullptr before dereferencing
 *   - Never write past capacity
 *   - Always release when done (or leak!)
 *
 * Each buffer is one 64-byte unit: a holder's updates of its buffer's count and metadata do not
 * move a line another holder's buffer lives on, and the pool finds a buffer's index from its
 * address with a shift.
 *
 * @note NOT RT-safe: Construction (the pool creates this struct at startup)
 * @note RT-safe: field access, clear(), canFit(), isValid(), setRefCount(), getRefCount()
 * @note RT-DEPENDS: addRef() (one atomic update; BufferPool.hpp, Atomic updates)
 */
struct alignas(64) MessageBuffer {
  /* ----------------------------- Data Members ----------------------------- */

  std::uint8_t* data{nullptr}; ///< Allocated buffer (actual message data).
  std::size_t capacity{0};     ///< Buffer size (bytes).
  std::size_t length{0};       ///< Actual message length (bytes).

  /* ----------------------------- Bus Metadata ----------------------------- */

  std::uint32_t fullUid{0};       ///< Component fullUid (source or target).
  std::uint16_t opcode{0};        ///< Operation code.
  std::uint16_t sequence{0};      ///< Sequence number (for ACK correlation).
  bool internalOrigin{false};     ///< true = internal message, false = external.
  std::uint8_t originServerId{0}; ///< Server the command arrived on (external only).
  bool ackRequested{false};       ///< Sender awaits a completion frame after execution.
  std::uint8_t status{0};         ///< Execution result (completion outbox entries).

  /* ----------------------------- Reference Counting ----------------------------- */

  /// References held: one when acquire() hands the buffer out. A holder raises it to share
  /// the buffer, and every holder gives its reference up with BufferPool::release(), which
  /// leaves it at one for the next acquire().
  std::atomic<std::uint32_t> refCount{1};

  /* ----------------------------- Debug/Safety ----------------------------- */

#ifndef NDEBUG
  std::uint32_t magic{0xDEADBEEF}; ///< Magic number (detect corruption).
  bool isAcquired{false};          ///< Debug: Track acquire/release state.
#endif

  /* ----------------------------- Methods ----------------------------- */

  /**
   * @brief Check if buffer is valid.
   * @return True if buffer has allocated data.
   * @note RT-safe: No allocation.
   */
  [[nodiscard]] bool isValid() const noexcept {
#ifndef NDEBUG
    // In debug mode, also check magic number
    return data != nullptr && capacity > 0 && magic == 0xDEADBEEF;
#else
    return data != nullptr && capacity > 0;
#endif
  }

  /**
   * @brief Clear metadata (does not deallocate buffer).
   * @note RT-safe: No allocation.
   */
  void clear() noexcept {
    length = 0;
    fullUid = 0;
    opcode = 0;
    sequence = 0;
    internalOrigin = false;
    originServerId = 0;
    ackRequested = false;
    status = 0;
    refCount.store(1, std::memory_order_relaxed); // Reset for next use.
  }

  /**
   * @brief Check if buffer has enough capacity for a message.
   * @param size Required size in bytes.
   * @return True if capacity >= size.
   * @note RT-safe: No allocation.
   */
  [[nodiscard]] bool canFit(std::size_t size) const noexcept { return capacity >= size; }

  /**
   * @brief Increment reference count.
   * @note RT-DEPENDS: one atomic update (BufferPool.hpp, Atomic updates).
   */
  void addRef() noexcept { refCount.fetch_add(1, std::memory_order_relaxed); }

  /**
   * @brief Set reference count for multicast.
   * @param count Number of recipients.
   * @note RT-safe: Atomic store.
   */
  void setRefCount(std::uint32_t count) noexcept {
    refCount.store(count, std::memory_order_release);
  }

  /**
   * @brief Get current reference count.
   * @return Current refcount value.
   * @note RT-safe: Atomic load.
   */
  [[nodiscard]] std::uint32_t getRefCount() const noexcept {
    return refCount.load(std::memory_order_acquire);
  }
};

} // namespace interface
} // namespace system_core

#endif // APEX_SYSTEM_CORE_INTERFACE_MESSAGE_BUFFER_HPP
