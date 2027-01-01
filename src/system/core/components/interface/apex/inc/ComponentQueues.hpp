#ifndef APEX_SYSTEM_CORE_INTERFACE_COMPONENT_QUEUES_HPP
#define APEX_SYSTEM_CORE_INTERFACE_COMPONENT_QUEUES_HPP
/**
 * @file ComponentQueues.hpp
 * @brief Per-component queue pairs for async command/telemetry routing.
 *
 * Each component gets a dedicated pair of queues, each with several producers and one consumer:
 * - cmdInbox: producers are the EXTERNAL_IO and TASK_EXEC threads; the consumer is the
 *   interface's command drain
 * - tlmOutbox: producers are any TASK_EXEC task posting for the component, which under the
 *   multi-thread scheduler is more than one thread (the telemetry manager posts with a
 *   subscribed component's UID from its own task); the consumer is the interface's
 *   telemetry drain
 *
 * This decouples network I/O timing from scheduler-driven component execution.
 *
 * Zero copy: the queues hold MessageBuffer pointers, not messages. A slot is one queue cell
 * whatever the message's size, and a push or a pop moves a pointer.
 */

#include "src/system/core/components/interface/apex/inc/MessageBuffer.hpp"
#include "src/utilities/concurrency/inc/LockFreeQueue.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <unordered_map>

namespace system_core {
namespace interface {

/* ----------------------------- Constants ----------------------------- */

/// Default command inbox capacity per component.
inline constexpr std::size_t DEFAULT_CMD_QUEUE_CAPACITY = 32;

/// Default telemetry outbox capacity per component.
inline constexpr std::size_t DEFAULT_TLM_QUEUE_CAPACITY = 64;

/* ----------------------------- ComponentQueues ----------------------------- */

/**
 * @struct ComponentQueues
 * @brief Queue pair for a single component.
 *
 * Message Flow:
 * 1. Interface receives APROTO command, allocates MessageBuffer, pushes pointer to cmdInbox
 * 2. Interface drains cmdInbox, calls component handleCommand(), releases buffer
 * 3. Component calls internalBus->postInternalTelemetry() with payload
 * 4. Interface allocates MessageBuffer, encodes APROTO, pushes pointer to tlmOutbox
 * 5. Interface drains tlmOutbox, transmits to TCP, releases buffer
 *
 * Design Constraints:
 * - Components never touch MessageBuffer or BufferPool directly
 * - Components use IInternalBus interface for sending messages
 * - Interface owns all buffer lifecycle management
 * - Maintains layering (system_component does not depend on interface library)
 *
 * Ownership:
 * - cmdInbox: Interface allocates -> pushes -> pops -> releases
 * - tlmOutbox: Interface allocates -> pushes -> pops -> releases
 *
 * Consumers: each queue is popped by one ApexInterface drain, on the one thread that runs it:
 * cmdInbox by drainCommandsToComponents(), tlmOutbox by drainTelemetryOutboxes(). The drains
 * pop with LockFreeQueue::tryPopSoleConsumer(), which is correct only while nothing else
 * pops the queue. No other thread may pop either queue while its drain can run, and that
 * covers a holder of the pointer ApexInterface::getQueues() returns.
 *
 * @note RT-DEPENDS: a push is LockFreeQueue::tryPush(), which repeats its claim while other
 *       producers push to the same queue. The drains' pop is RT-safe (LockFreeQueue.hpp).
 */
struct ComponentQueues {
  apex::concurrency::LockFreeQueue<MessageBuffer*>
      cmdInbox; ///< EXTERNAL_IO and TASK_EXEC producers; the command drain consumes.
  apex::concurrency::LockFreeQueue<MessageBuffer*>
      tlmOutbox; ///< TASK_EXEC producers; the telemetry drain consumes.

  /**
   * @brief Construct queue pair with specified capacities.
   * @param cmdCapacity Command inbox capacity.
   * @param tlmCapacity Telemetry outbox capacity.
   * @note NOT RT-safe: Allocates queue storage.
   */
  ComponentQueues(std::size_t cmdCapacity = DEFAULT_CMD_QUEUE_CAPACITY,
                  std::size_t tlmCapacity = DEFAULT_TLM_QUEUE_CAPACITY)
      : cmdInbox(cmdCapacity), tlmOutbox(tlmCapacity) {}

  // Non-copyable / non-movable (the queues are).
  ComponentQueues(const ComponentQueues&) = delete;
  ComponentQueues& operator=(const ComponentQueues&) = delete;
  ComponentQueues(ComponentQueues&&) = delete;
  ComponentQueues& operator=(ComponentQueues&&) = delete;
};

/* ----------------------------- QueueManager ----------------------------- */

/**
 * @class QueueManager
 * @brief Manages per-component queue pairs.
 *
 * The interface owns a QueueManager that allocates queue pairs during
 * component registration (before freeze). After freeze, queue allocation
 * is disabled and only queue operations are allowed.
 *
 * @note Allocation is NOT RT-safe. The queues' own operations carry the labels
 *       ComponentQueues gives them.
 */
class QueueManager {
public:
  /**
   * @brief Construct manager with default queue capacities.
   * @param cmdCapacity Default command inbox capacity per component.
   * @param tlmCapacity Default telemetry outbox capacity per component.
   */
  explicit QueueManager(std::size_t cmdCapacity = DEFAULT_CMD_QUEUE_CAPACITY,
                        std::size_t tlmCapacity = DEFAULT_TLM_QUEUE_CAPACITY) noexcept
      : cmdCapacity_(cmdCapacity), tlmCapacity_(tlmCapacity) {}

  /**
   * @brief Allocate queue pair for a component.
   * @param fullUid Component's fullUid.
   * @return Pointer to allocated queues, or nullptr if frozen or already exists.
   * @note NOT RT-safe: Allocates memory.
   */
  ComponentQueues* allocate(std::uint32_t fullUid) noexcept;

  /**
   * @brief Get queue pair for a component.
   * @param fullUid Component's fullUid.
   * @return Pointer to queues, or nullptr if not found.
   * @note RT-safe: No allocation.
   */
  [[nodiscard]] ComponentQueues* get(std::uint32_t fullUid) noexcept;

  /**
   * @brief Freeze manager (disable further allocation).
   * @note Call after all components are registered.
   */
  void freeze() noexcept { frozen_ = true; }

  /**
   * @brief Check if manager is frozen.
   * @return True if frozen.
   */
  [[nodiscard]] bool isFrozen() const noexcept { return frozen_; }

  /**
   * @brief Get number of registered components.
   * @return Queue pair count.
   */
  [[nodiscard]] std::size_t size() const noexcept { return queues_.size(); }

  /**
   * @brief Iterate over all queue pairs (for draining outboxes).
   * @tparam F Callable with signature void(std::uint32_t fullUid, ComponentQueues& q).
   * @param fn Function to call for each component.
   * @note RT-safe if fn is RT-safe.
   */
  template <typename F> void forEach(F&& fn) noexcept {
    for (auto& [uid, q] : queues_) {
      fn(uid, *q);
    }
  }

private:
  std::unordered_map<std::uint32_t, std::unique_ptr<ComponentQueues>> queues_;
  std::size_t cmdCapacity_;
  std::size_t tlmCapacity_;
  bool frozen_{false};
};

} // namespace interface
} // namespace system_core

#endif // APEX_SYSTEM_CORE_INTERFACE_COMPONENT_QUEUES_HPP
