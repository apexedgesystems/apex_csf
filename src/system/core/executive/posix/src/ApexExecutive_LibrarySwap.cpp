/**
 * @file ApexExecutive_LibrarySwap.cpp
 * @brief The two steps of a RELOAD_LIBRARY swap on the task thread,
 *        reclamation of the plugin it replaced, and the hand-over of a
 *        reload an action asked for.
 *
 * The RELOAD_LIBRARY handler loads and initializes the replacement on the
 * external I/O thread. What it must not do there is rewrite the bindings
 * the task thread and the scheduler's workers work through, or destroy an
 * instance they may still be using. This file holds the steps that take
 * care of that:
 *
 *  - Both steps run on the task thread while the scheduler reports every
 *    dispatched task settled and the I/O thread waits. The task thread
 *    drains commands to components, dispatches tasks and runs the action
 *    phase, so at those points no drain, worker or command holds either
 *    instance. The scheduler's entries and the registry's entries are
 *    each bound to the replacement whole or not at all.
 *  - The publication binds the scheduler's entries. The registry goes on
 *    naming the replaced instance, which is locked and at rest, while
 *    the I/O thread tells the replacement the bus is ready: whatever a
 *    task of another component obtains from the registry meanwhile, by
 *    any of its queries, is the replaced instance's, and nothing the
 *    replacement's hook writes can be reached through it.
 *  - The binding points the registry's entries and the component list at
 *    the replacement once its hook has returned. The hand-over's mutex
 *    orders the hook's writes ahead of it, and the dispatch that follows
 *    orders it ahead of every task that reads the entries. Afterwards
 *    nothing the scheduler or the registry hands out belongs to the
 *    instance that was replaced.
 *  - The replaced plugin is destroyed on the I/O thread at the top of its
 *    next loop, after the handler that retired it has returned.
 *  - A reload that reaches the handler on the task thread is recorded and
 *    run by the I/O thread at the top of its loop: loading a library and
 *    initializing a component do not belong in a cycle.
 */

#include "src/system/core/executive/posix/inc/ApexExecutive.hpp"
#include "src/system/core/executive/posix/inc/ExecutiveStatus.hpp"
#include "src/system/core/infrastructure/system_component/base/inc/CommandResult.hpp"
#include "src/system/core/infrastructure/logs/inc/SystemLog.hpp"
#include "src/utilities/helpers/inc/Cpu.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

#include <fmt/core.h>

using namespace executive;
using system_core::system_component::CommandResult;
using system_core::system_component::PluginLoader;
using system_core::system_component::SystemComponentBase;

/* ----------------------------- Publication ----------------------------- */

ApexExecutive::LibrarySwapOutcome
ApexExecutive::publishLibrarySwapHere(std::uint32_t fullUid, SystemComponentBase& oldComp,
                                      SystemComponentBase& newComp) noexcept {
  LibrarySwapOutcome out{};
  if (!scheduler_.settled()) {
    out.status = static_cast<std::uint8_t>(ExecCommandResult::NOT_QUIESCENT);
    return out;
  }

  for (const auto& entry : scheduler_.entries()) {
    if (entry.fullUid == fullUid) {
      ++out.tasksExpected;
    }
  }

  // The registry and the scheduler each rebind whole or not at all. The
  // registry is asked first whether it can, so a refusal by either leaves
  // both on the old instance.
  using RegistryStatus = system_core::registry::Status;
  if (registry_.canRebindComponent(fullUid, newComp) != RegistryStatus::SUCCESS) {
    out.status = static_cast<std::uint8_t>(ExecCommandResult::REGISTRY_FAILED);
    return out;
  }

  out.tasksReplaced = scheduler_.replaceComponentTasks(fullUid, newComp);
  if (out.tasksReplaced < out.tasksExpected) {
    out.status = static_cast<std::uint8_t>(ExecCommandResult::TASK_MISMATCH);
    return out;
  }

  out.status = static_cast<std::uint8_t>(CommandResult::SUCCESS);
  return out;
}

ApexExecutive::LibrarySwapOutcome
ApexExecutive::bindLibrarySwapHere(std::uint32_t fullUid, SystemComponentBase& oldComp,
                                   SystemComponentBase& newComp) noexcept {
  LibrarySwapOutcome out{};
  if (!scheduler_.settled()) {
    out.status = static_cast<std::uint8_t>(ExecCommandResult::NOT_QUIESCENT);
    return out;
  }

  // The registry was asked at the publication and is asked again by the
  // rebind: a replacement may offer less once its hook has run. Refused,
  // the scheduler's entries go back, so both are on the old instance.
  using RegistryStatus = system_core::registry::Status;
  if (registry_.rebindComponent(fullUid, newComp) != RegistryStatus::SUCCESS) {
    static_cast<void>(scheduler_.replaceComponentTasks(fullUid, oldComp));
    out.status = static_cast<std::uint8_t>(ExecCommandResult::REGISTRY_FAILED);
    return out;
  }

  for (auto& regComp : registeredComponents_) {
    if (regComp == &oldComp) {
      regComp = &newComp;
      break;
    }
  }

  out.status = static_cast<std::uint8_t>(CommandResult::SUCCESS);
  return out;
}

void ApexExecutive::serviceLibrarySwap() noexcept {
  std::unique_lock lock(swapMutex_);
  if (swap_.phase != LibrarySwap::Phase::PENDING) {
    return;
  }
  if (swap_.tprmDir != nullptr) {
    // A parameter reload: the component loads here, where no task of its
    // own is running, none is being dispatched and the action phase is
    // not reading its data.
    if (!scheduler_.settled()) {
      return; // Still pending: the next settled point takes it.
    }
    const std::uint64_t LOAD_BEGIN_NS = apex::helpers::cpu::getMonotonicNs();
    swap_.tprmIngest = swap_.oldComp->loadTprm(*swap_.tprmDir);
    swap_.tprmLoadNs = apex::helpers::cpu::getMonotonicNs() - LOAD_BEGIN_NS;
    swap_.outcome.status = static_cast<std::uint8_t>(CommandResult::SUCCESS);
  } else if (swap_.bindRegistry) {
    const LibrarySwapOutcome OUT =
        bindLibrarySwapHere(swap_.fullUid, *swap_.oldComp, *swap_.newComp);
    if (OUT.status == static_cast<std::uint8_t>(ExecCommandResult::NOT_QUIESCENT)) {
      return; // Still pending: the next settled point takes it.
    }
    swap_.outcome = OUT;
    // Bound or refused, the scheduler and the registry name one instance
    // again: this thread's action phase and command delivery resume, in
    // this cycle when one is running.
    replacementPreparing_ = false;
  } else {
    const LibrarySwapOutcome OUT =
        publishLibrarySwapHere(swap_.fullUid, *swap_.oldComp, *swap_.newComp);
    if (OUT.status == static_cast<std::uint8_t>(ExecCommandResult::NOT_QUIESCENT)) {
      return; // Still pending: the next settled point takes it.
    }
    swap_.outcome = OUT;
    if (OUT.status == static_cast<std::uint8_t>(CommandResult::SUCCESS)) {
      // Published, and not yet told the bus is ready: that is the
      // requester's to do, on its thread, once it sees DONE. Until it
      // has asked for the registry to be bound, this thread keeps its
      // action phase and its command delivery off.
      replacementPreparing_ = true;
    }
  }
  swap_.phase = LibrarySwap::Phase::DONE;
  swapPending_.store(false, std::memory_order_release);
  lock.unlock();
  cvSwapDone_.notify_all();
}

std::uint64_t ApexExecutive::librarySwapWaitNs() const noexcept {
  constexpr std::uint64_t FLOOR_NS = 2'000'000'000U;
  constexpr std::uint64_t ONE_SECOND_NS = 1'000'000'000U;
  const std::uint64_t PERIOD_NS =
      ONE_SECOND_NS / std::max<std::uint64_t>(1U, static_cast<std::uint64_t>(clockFrequency_));
  return std::max(FLOOR_NS, 4U * PERIOD_NS);
}

bool ApexExecutive::handOverToTaskThread(const LibrarySwap& request, LibrarySwap& done,
                                         std::uint64_t& waitNs) noexcept {
  const std::uint64_t ASKED_NS = apex::helpers::cpu::getMonotonicNs();

  // Hand the request to the task thread and wait for it. Once that thread
  // has ended nothing is carried out, and the request is refused at once.
  {
    std::lock_guard lock(swapMutex_);
    if (swapClosed_) {
      waitNs = 0;
      return false;
    }
    swap_ = request;
    swap_.phase = LibrarySwap::Phase::PENDING;
    swapPending_.store(true, std::memory_order_release);
  }
  {
    // The task thread may be waiting for a tick or parked in a pause;
    // the flag changes under the mutex those waits use, so neither misses it.
    std::lock_guard lock(cvMutex_);
    swapKick_.store(true, std::memory_order_release);
  }
  cvClockTick_.notify_all();
  cvPause_.notify_all();

  std::unique_lock lock(swapMutex_);
  const bool DONE =
      cvSwapDone_.wait_for(
          lock, std::chrono::nanoseconds(librarySwapWaitNs()),
          [this]() { return swap_.phase == LibrarySwap::Phase::DONE || swapClosed_; }) &&
      swap_.phase == LibrarySwap::Phase::DONE;
  if (DONE) {
    done = swap_;
  } else {
    // Not taken: the task thread holds this mutex from start to end of
    // what it carries out, so the request is withdrawn whole and nothing
    // was changed.
    swapPending_.store(false, std::memory_order_release);
  }
  swap_ = LibrarySwap{};
  waitNs = apex::helpers::cpu::getMonotonicNs() - ASKED_NS;
  return DONE;
}

ApexExecutive::LibrarySwapOutcome
ApexExecutive::publishLibrarySwap(std::uint32_t fullUid, SystemComponentBase& oldComp,
                                  SystemComponentBase& newComp) noexcept {
  LibrarySwap request{};
  request.fullUid = fullUid;
  request.oldComp = &oldComp;
  request.newComp = &newComp;

  LibrarySwap done{};
  LibrarySwapOutcome out{};
  std::uint64_t waitNs = 0;
  if (handOverToTaskThread(request, done, waitNs)) {
    out = done.outcome;
  } else {
    out.status = static_cast<std::uint8_t>(ExecCommandResult::NOT_QUIESCENT);
  }
  out.waitNs = waitNs;
  return out;
}

ApexExecutive::LibrarySwapOutcome
ApexExecutive::bindLibrarySwap(std::uint32_t fullUid, SystemComponentBase& oldComp,
                               SystemComponentBase& newComp) noexcept {
  LibrarySwap request{};
  request.fullUid = fullUid;
  request.oldComp = &oldComp;
  request.newComp = &newComp;
  request.bindRegistry = true;

  LibrarySwapOutcome out{};
  std::uint64_t waitedNs = 0;
  for (;;) {
    LibrarySwap done{};
    std::uint64_t waitNs = 0;
    const bool CARRIED_OUT = handOverToTaskThread(request, done, waitNs);
    waitedNs += waitNs;
    if (CARRIED_OUT) {
      out = done.outcome;
      break;
    }
    bool ended = false;
    {
      std::lock_guard lock(swapMutex_);
      ended = swapClosed_;
    }
    if (ended) {
      out.status = static_cast<std::uint8_t>(ExecCommandResult::NOT_QUIESCENT);
      break;
    }
    sysLog_->warning(label(), static_cast<std::uint8_t>(executive::Status::WARN_SWAP_FAILED),
                     fmt::format("RELOAD_LIBRARY: tasks have not come to rest in {} ms to bind "
                                 "0x{:06X}; actions and queued commands stay held, asking again",
                                 waitedNs / 1'000'000U, fullUid));
    if (auto* sl = fileSystem_.swapLog()) {
      sl->warning("SWAP", static_cast<std::uint8_t>(ExecCommandResult::NOT_QUIESCENT),
                  fmt::format("RELOAD_LIBRARY_BIND_WAIT: uid=0x{:06X} waited_us={}", fullUid,
                              waitedNs / 1000U));
    }
  }
  out.waitNs = waitedNs;
  return out;
}

ApexExecutive::TprmApplyOutcome
ApexExecutive::applyTprmAtSettledPoint(SystemComponentBase& comp,
                                       const std::filesystem::path& dir) noexcept {
  LibrarySwap request{};
  request.fullUid = comp.fullUid();
  request.oldComp = &comp;
  request.tprmDir = &dir;

  LibrarySwap done{};
  TprmApplyOutcome out{};
  out.applied = handOverToTaskThread(request, done, out.waitNs);
  if (out.applied) {
    out.ingest = done.tprmIngest;
    out.loadNs = done.tprmLoadNs;
  }
  return out;
}

/* ----------------------------- Control thread ----------------------------- */

void ApexExecutive::serviceLibraryControl() noexcept {
  // Each retired loader destroys its component and closes its library.
  // The handler that retired it has returned, and with it the last use
  // of the old instance on this thread.
  if (!retiredPlugins_.empty()) {
    const std::size_t COUNT = retiredPlugins_.size();
    const std::uint64_t BEGIN_NS = apex::helpers::cpu::getMonotonicNs();
    retiredPlugins_.clear();
    if (auto* sl = fileSystem_.swapLog()) {
      sl->info("SWAP", fmt::format("RELOAD_LIBRARY_RECLAIMED: plugins={} us={}", COUNT,
                                   (apex::helpers::cpu::getMonotonicNs() - BEGIN_NS) / 1000U));
    }
  }

  if (deferredReloadUid_.load(std::memory_order_acquire) != NO_DEFERRED_RELOAD) {
    const std::uint32_t UID =
        deferredReloadUid_.exchange(NO_DEFERRED_RELOAD, std::memory_order_acq_rel);
    std::array<std::uint8_t, sizeof(UID)> payload{};
    std::memcpy(payload.data(), &UID, sizeof(UID));
    std::vector<std::uint8_t> response;
    // The outcome goes to the system log and the swap log; the action
    // that asked has long returned.
    static_cast<void>(handleCommand(
        static_cast<std::uint16_t>(Opcode::RELOAD_LIBRARY),
        apex::compat::rospan<std::uint8_t>{payload.data(), payload.size()}, response));
  }
}
