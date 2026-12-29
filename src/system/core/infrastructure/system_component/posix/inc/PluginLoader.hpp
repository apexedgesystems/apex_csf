/**
 * @file PluginLoader.hpp
 * @brief Loads and manages a single component plugin (.so) via dlopen.
 *
 * Lifecycle:
 *   1. load(path) — dlopen, resolve factory symbols, create component
 *   2. component() — access the live instance
 *   3. unload() — destroy component, dlclose
 *   4. reload(path) — unload + load (caller must re-register)
 *
 * Thread safety: NOT thread-safe. Caller must ensure component is locked
 * and not executing during load/unload/reload.
 *
 * @note NOT RT-safe: Control-plane only (dlopen/dlclose allocate).
 */

#ifndef APEX_SYSTEM_CORE_PLUGIN_LOADER_HPP
#define APEX_SYSTEM_CORE_PLUGIN_LOADER_HPP

#include "src/system/core/infrastructure/system_component/posix/inc/PluginInterface.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>

namespace system_core {
namespace system_component {

/* ----------------------------- PluginLoader ----------------------------- */

class PluginLoader {
public:
  PluginLoader() = default;
  ~PluginLoader() { unload(); }

  // Non-copyable, movable.
  PluginLoader(const PluginLoader&) = delete;
  PluginLoader& operator=(const PluginLoader&) = delete;
  PluginLoader(PluginLoader&& other) noexcept;
  PluginLoader& operator=(PluginLoader&& other) noexcept;

  /**
   * @brief Load a component plugin from a shared library.
   * @param soPath Path to the .so file; a file name alone is the file of
   *               that name in the working directory.
   * @return 0 on success, nonzero error code on failure.
   *
   * The library loaded is the file at soPath when the call is made, also
   * when a library opened earlier from that path, or from another spelling
   * of it, is still loaded: the file is opened under a spelling of the path
   * that no other load through PluginLoader in the process has used (empty
   * and "." components added between directory and file name, 193
   * characters at most, after "./" for a file name alone), and that
   * spelling is what the linker's messages and a debugger show. A library
   * the process opens by another route is outside that count. The
   * directory is resolved by the file system as the caller wrote it. Two
   * paths to one unchanged file still share one mapped library, and a
   * library the plugin depends on that is already loaded is not loaded
   * again.
   * A path the added characters take past PATH_MAX is refused (17).
   *
   * Error codes:
   *   17 — dlopen failed
   *   18 — factory symbol not found
   *   19 — component creation failed
   *   20 — plugin ABI version missing or mismatched
   */
  [[nodiscard]] std::uint8_t load(const std::filesystem::path& soPath) noexcept;

  /**
   * @brief Unload the current plugin (destroy component + dlclose).
   * @note Safe to call when nothing is loaded.
   */
  void unload() noexcept;

  /**
   * @brief Unload current plugin and load a new one.
   * @param soPath Path to the new .so file.
   * @return 0 on success, nonzero error code on failure.
   */
  [[nodiscard]] std::uint8_t reload(const std::filesystem::path& soPath) noexcept;

  /// Get the live component instance (nullptr if not loaded).
  [[nodiscard]] SystemComponentBase* component() noexcept { return component_; }
  [[nodiscard]] const SystemComponentBase* component() const noexcept { return component_; }

  /// Check if a plugin is currently loaded.
  [[nodiscard]] bool isLoaded() const noexcept { return handle_ != nullptr; }

  /// Get the path of the currently loaded .so.
  [[nodiscard]] const std::filesystem::path& path() const noexcept { return path_; }

  /**
   * @brief Reason the last load() was refused; nullptr after a load that
   *        succeeded or before any load.
   * @note The text is the loader's own copy, cut to ERROR_TEXT_BYTES - 1
   *       characters: the dynamic linker's message does not outlive the
   *       next dl* call, and load() closes the library it refuses.
   */
  [[nodiscard]] const char* lastError() const noexcept {
    return hasError_ ? errorText_.data() : nullptr;
  }

  /// Storage for the last error text, terminator included.
  static constexpr std::size_t ERROR_TEXT_BYTES = 256;

private:
  /// Keep a copy of TEXT as the last error ("unknown" when it is null).
  void setError(const char* text) noexcept;

  void* handle_{nullptr};
  ApexPluginCreateFn createFn_{nullptr};
  ApexPluginDestroyFn destroyFn_{nullptr};
  SystemComponentBase* component_{nullptr};
  std::filesystem::path path_;
  std::array<char, ERROR_TEXT_BYTES> errorText_{};
  bool hasError_{false};
};

} // namespace system_component
} // namespace system_core

#endif // APEX_SYSTEM_CORE_PLUGIN_LOADER_HPP
