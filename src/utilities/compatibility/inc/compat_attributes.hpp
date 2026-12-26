#ifndef APEX_UTILITIES_COMPATIBILITY_ATTRIBUTES_HPP
#define APEX_UTILITIES_COMPATIBILITY_ATTRIBUTES_HPP

/**
 * @file compat_attributes.hpp
 * @brief Compiler portability macros for hot paths and branch prediction.
 *
 * Defines COMPAT_HOT, COMPAT_ALWAYS_INLINE, COMPAT_LIKELY(x), and
 * COMPAT_UNLIKELY(x) with safe fallbacks on compilers that do not support
 * GCC/Clang attributes/builtins.
 */

/* ----------------------------- Macros ----------------------------- */

/// @def COMPAT_HOT
/// @brief Hint that a function is hot (frequently executed).
#if defined(__GNUC__) || defined(__clang__)
#define COMPAT_HOT __attribute__((hot))
#else
#define COMPAT_HOT
#endif

/// @def COMPAT_ALWAYS_INLINE
/// @brief Builds a function into each of its callers, whatever the optimizer would choose.
/// For a short function on a timed path whose call the compiler would otherwise keep. The
/// definition must be visible at every call. Falls back to `inline`, a request only.
#if defined(__GNUC__) || defined(__clang__)
#define COMPAT_ALWAYS_INLINE inline __attribute__((always_inline))
#else
#define COMPAT_ALWAYS_INLINE inline
#endif

/// @def COMPAT_LIKELY(x)
/// @brief Branch prediction hint indicating the expression is likely true.
#if defined(__GNUC__) || defined(__clang__)
#define COMPAT_LIKELY(x) (__builtin_expect(!!(x), 1))
#else
#define COMPAT_LIKELY(x) (x)
#endif

/// @def COMPAT_UNLIKELY(x)
/// @brief Branch prediction hint indicating the expression is likely false.
#if defined(__GNUC__) || defined(__clang__)
#define COMPAT_UNLIKELY(x) (__builtin_expect(!!(x), 0))
#else
#define COMPAT_UNLIKELY(x) (x)
#endif

#endif // APEX_UTILITIES_COMPATIBILITY_ATTRIBUTES_HPP
