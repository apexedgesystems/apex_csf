/**
 * @file PluginLoader.cpp
 * @brief Implementation of PluginLoader (dlopen/dlclose wrapper).
 */

#include "src/system/core/infrastructure/system_component/posix/inc/PluginLoader.hpp"
#include "src/utilities/helpers/inc/Strings.hpp"

#include <dlfcn.h>

#include <atomic>
#include <cstdint>
#include <string>
#include <utility>

namespace system_core {
namespace system_component {

/* ----------------------------- File Helpers ----------------------------- */

namespace {

/// Loads begun in this process; each load takes the next number.
std::atomic<std::uint64_t> loadCount{0};

/**
 * @brief Spell SO_PATH for the dynamic linker in a way no other load of
 *        this process has, whatever spelling of the directory each caller
 *        used: the directory, NUMBER written as path components that name
 *        no other place, and the file name.
 *
 * The linker knows a loaded library by the text it was opened under and
 * answers a second request for the same text with the library it already
 * has, whatever the file holds by then. An empty component ("//") and a
 * "." component between a directory and a file name both leave the path
 * naming the same file, so they serve as the two digits.
 *
 * Each bit of NUMBER is two components, and the lowest bit stands next to
 * the file name. The left one of a pair is "." at the highest bit and
 * empty at every other; the right one is "." for a one and empty for a
 * zero. Read from the file name leftward, the pairs give the number and
 * say where it ends, so the text left of them (the caller's directory,
 * which may itself end in such components) cannot make two numbers read
 * alike. Load 0 of "dir/a.so" is "dir/.//a.so" and load 5 is
 * "dir/././///./a.so"; the text grows by two or three characters for
 * each doubling of NUMBER, 193 at most.
 */
std::string spellingForLoad(const std::filesystem::path& soPath, std::uint64_t number) {
  std::string text = soPath.has_parent_path() ? soPath.parent_path().string() : std::string(".");
  if (text.back() != '/') {
    text += '/';
  }

  std::uint64_t bit = 1U;
  while ((number / bit) > 1U) {
    bit <<= 1U;
  }
  const std::uint64_t HIGHEST = bit;
  for (; bit != 0U; bit >>= 1U) {
    text += (bit == HIGHEST) ? "./" : "/";
    text += ((number & bit) != 0U) ? "./" : "/";
  }
  text += soPath.filename().string();
  return text;
}

} // namespace

/* ----------------------------- PluginLoader Methods ----------------------------- */

PluginLoader::PluginLoader(PluginLoader&& other) noexcept
    : handle_(other.handle_), createFn_(other.createFn_), destroyFn_(other.destroyFn_),
      component_(other.component_), path_(std::move(other.path_)), errorText_(other.errorText_),
      hasError_(other.hasError_) {
  other.handle_ = nullptr;
  other.createFn_ = nullptr;
  other.destroyFn_ = nullptr;
  other.component_ = nullptr;
  other.hasError_ = false;
}

PluginLoader& PluginLoader::operator=(PluginLoader&& other) noexcept {
  if (this != &other) {
    unload();
    handle_ = other.handle_;
    createFn_ = other.createFn_;
    destroyFn_ = other.destroyFn_;
    component_ = other.component_;
    path_ = std::move(other.path_);
    errorText_ = other.errorText_;
    hasError_ = other.hasError_;
    other.handle_ = nullptr;
    other.createFn_ = nullptr;
    other.destroyFn_ = nullptr;
    other.component_ = nullptr;
    other.hasError_ = false;
  }
  return *this;
}

void PluginLoader::setError(const char* text) noexcept {
  apex::helpers::strings::copyToFixedArray(errorText_, text != nullptr ? text : "unknown");
  hasError_ = true;
}

std::uint8_t PluginLoader::load(const std::filesystem::path& soPath) noexcept {
  // Unload any existing plugin first.
  unload();

  // Open the file under a spelling of its own, so that the library mapped
  // is the file now at the path and not one opened from that path before.
  // RTLD_NOW resolves all symbols immediately.
  const std::string SPELLING =
      spellingForLoad(soPath, loadCount.fetch_add(1, std::memory_order_relaxed));
  handle_ = ::dlopen(SPELLING.c_str(), RTLD_NOW);
  if (handle_ == nullptr) {
    setError(::dlerror());
    return 17; // DLOPEN_FAILED
  }

  // ABI gate before ANY C++ call into the plugin: a mismatched vtable
  // layout makes every virtual call undefined behavior, so a plugin that
  // predates versioning (symbol absent) or bakes a different version is
  // refused while it is still just a handle.
  void* abiSym = ::dlsym(handle_, APEX_PLUGIN_ABI_SYMBOL);
  if (abiSym == nullptr) {
    setError("plugin predates ABI versioning (rebuild against current tree)");
    ::dlclose(handle_);
    handle_ = nullptr;
    return 20; // ABI_MISMATCH
  }
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
  const std::uint32_t PLUGIN_ABI = reinterpret_cast<ApexPluginAbiFn>(abiSym)();
  if (PLUGIN_ABI != APEX_PLUGIN_ABI_VERSION) {
    setError("plugin ABI version mismatch (rebuild against current tree)");
    ::dlclose(handle_);
    handle_ = nullptr;
    return 20; // ABI_MISMATCH
  }

  // Resolve create factory.
  void* createSym = ::dlsym(handle_, APEX_PLUGIN_CREATE_SYMBOL);
  if (createSym == nullptr) {
    // The linker's text lives until the next dl* call; dlclose() is one.
    setError(::dlerror());
    ::dlclose(handle_);
    handle_ = nullptr;
    return 18; // FACTORY_NOT_FOUND
  }

  // Resolve destroy factory.
  void* destroySym = ::dlsym(handle_, APEX_PLUGIN_DESTROY_SYMBOL);
  if (destroySym == nullptr) {
    setError(::dlerror());
    ::dlclose(handle_);
    handle_ = nullptr;
    return 18; // FACTORY_NOT_FOUND
  }

  // Cast to typed function pointers.
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
  createFn_ = reinterpret_cast<ApexPluginCreateFn>(createSym);
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
  destroyFn_ = reinterpret_cast<ApexPluginDestroyFn>(destroySym);

  // Create the component instance.
  component_ = createFn_();
  if (component_ == nullptr) {
    setError("apex_create_component() returned nullptr");
    ::dlclose(handle_);
    handle_ = nullptr;
    createFn_ = nullptr;
    destroyFn_ = nullptr;
    return 19; // INIT_FAILED
  }

  path_ = soPath;
  hasError_ = false;
  return 0;
}

void PluginLoader::unload() noexcept {
  if (component_ != nullptr && destroyFn_ != nullptr) {
    destroyFn_(component_);
  }
  component_ = nullptr;
  createFn_ = nullptr;
  destroyFn_ = nullptr;

  if (handle_ != nullptr) {
    ::dlclose(handle_);
    handle_ = nullptr;
  }

  path_.clear();
}

std::uint8_t PluginLoader::reload(const std::filesystem::path& soPath) noexcept {
  unload();
  return load(soPath);
}

} // namespace system_component
} // namespace system_core
