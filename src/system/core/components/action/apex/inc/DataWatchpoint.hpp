#ifndef APEX_SYSTEM_CORE_DATA_WATCHPOINT_HPP
#define APEX_SYSTEM_CORE_DATA_WATCHPOINT_HPP
/**
 * @file DataWatchpoint.hpp
 * @brief Conditional data triggers with type-aware comparison.
 *
 * DataWatchpoint monitors a byte range in a registered data block and
 * evaluates a predicate each cycle. Once the predicate has held for the
 * configured debounce (minFireCount consecutive true evaluations; 0 means
 * the rising edge), the watchpoint fires its event ID once per predicate
 * excursion; the event can trigger DataActions with ON_EVENT triggers.
 *
 * Supported predicates:
 *   - Comparison: GT, LT, GE, LE, EQ, NE (type-aware via WatchDataType)
 *   - Bitfield: BIT_SET, BIT_CLEAR (raw byte checks)
 *   - Change: CHANGED (value differs from last evaluation)
 *   - Custom: User-supplied Delegate for arbitrary logic
 *
 * WatchpointGroup combines multiple watchpoints with AND/OR logic or
 * a custom delegate for cross-variable equations.
 *
 * RT-safe: All operations bounded, noexcept, no allocation.
 *
 * Usage:
 * @code
 *   // Watch altitude > 150.0 on HilPlantModel OUTPUT
 *   DataWatchpoint wp{};
 *   wp.target = {0x007800, DataCategory::OUTPUT, 36, 4};
 *   wp.predicate = WatchPredicate::GT;
 *   wp.dataType = WatchDataType::FLOAT32;
 *   wp.eventId = 1;
 *   float threshold = 150.0F;
 *   std::memcpy(wp.threshold.data(), &threshold, 4);
 *   wp.armed = true;
 *
 *   // Custom predicate via delegate
 *   DataWatchpoint custom{};
 *   custom.target = {0x007800, DataCategory::OUTPUT, 36, 4};
 *   custom.predicate = WatchPredicate::CUSTOM;
 *   custom.customAssess = {myPredicate, &myCtx};
 *   custom.armed = true;
 *
 *   // Group: altitude > 150 AND velocity < 10
 *   WatchpointGroup group{};
 *   group.refs = {1, 2};
 *   group.count = 2;
 *   group.logic = GroupLogic::AND;
 *   group.eventId = 5;
 *   group.armed = true;
 * @endcode
 */

#include "src/system/core/components/action/apex/inc/ActionEngineConfig.hpp"
#include "src/system/core/infrastructure/system_component/posix/inc/DataTarget.hpp"
#include "src/utilities/concurrency/inc/Delegate.hpp"
#include "src/utilities/compatibility/inc/compat_attributes.hpp"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>

#include <array>

namespace system_core {
namespace data {

/* ----------------------------- Constants ----------------------------- */

/// Maximum number of concurrent watchpoints.
constexpr std::size_t WATCHPOINT_TABLE_SIZE = Config::WATCHPOINT_COUNT;

/// Maximum threshold/value size in bytes.
constexpr std::size_t WATCH_VALUE_SIZE = Config::WATCH_VALUE_SIZE;

/* ----------------------------- WatchPredicate ----------------------------- */

/**
 * @enum WatchPredicate
 * @brief Comparison operation for watchpoint evaluation.
 */
enum class WatchPredicate : std::uint8_t {
  GT = 0,        ///< Greater than threshold.
  LT = 1,        ///< Less than threshold.
  GE = 2,        ///< Greater or equal.
  LE = 3,        ///< Less or equal.
  EQ = 4,        ///< Equal to threshold.
  NE = 5,        ///< Not equal to threshold.
  BIT_SET = 6,   ///< (value & threshold) == threshold.
  BIT_CLEAR = 7, ///< (value & threshold) == 0.
  CHANGED = 8,   ///< Value differs from last evaluation.
  CUSTOM = 9     ///< User-supplied delegate (customAssess field).
};

/**
 * @brief Human-readable string for WatchPredicate.
 * @param p Predicate value.
 * @return Static string.
 * @note RT-safe: O(1).
 */
[[nodiscard]] inline const char* toString(WatchPredicate p) noexcept {
  switch (p) {
  case WatchPredicate::GT:
    return "GT";
  case WatchPredicate::LT:
    return "LT";
  case WatchPredicate::GE:
    return "GE";
  case WatchPredicate::LE:
    return "LE";
  case WatchPredicate::EQ:
    return "EQ";
  case WatchPredicate::NE:
    return "NE";
  case WatchPredicate::BIT_SET:
    return "BIT_SET";
  case WatchPredicate::BIT_CLEAR:
    return "BIT_CLEAR";
  case WatchPredicate::CHANGED:
    return "CHANGED";
  case WatchPredicate::CUSTOM:
    return "CUSTOM";
  }
  return "UNKNOWN";
}

/* ----------------------------- WatchDataType ----------------------------- */

/**
 * @enum WatchDataType
 * @brief Data type for type-aware comparison.
 *
 * The evaluator interprets the watched bytes and threshold using this type
 * to perform correct signed/unsigned/floating-point comparison.
 */
enum class WatchDataType : std::uint8_t {
  UINT8 = 0,   ///< Unsigned 8-bit integer.
  UINT16 = 1,  ///< Unsigned 16-bit integer.
  UINT32 = 2,  ///< Unsigned 32-bit integer.
  UINT64 = 3,  ///< Unsigned 64-bit integer.
  INT8 = 4,    ///< Signed 8-bit integer.
  INT16 = 5,   ///< Signed 16-bit integer.
  INT32 = 6,   ///< Signed 32-bit integer.
  INT64 = 7,   ///< Signed 64-bit integer.
  FLOAT32 = 8, ///< IEEE 754 single precision.
  FLOAT64 = 9, ///< IEEE 754 double precision.
  RAW = 10     ///< Byte-level comparison (memcmp).
};

/**
 * @brief Human-readable string for WatchDataType.
 * @param t Type value.
 * @return Static string.
 * @note RT-safe: O(1).
 */
[[nodiscard]] inline const char* toString(WatchDataType t) noexcept {
  switch (t) {
  case WatchDataType::UINT8:
    return "UINT8";
  case WatchDataType::UINT16:
    return "UINT16";
  case WatchDataType::UINT32:
    return "UINT32";
  case WatchDataType::UINT64:
    return "UINT64";
  case WatchDataType::INT8:
    return "INT8";
  case WatchDataType::INT16:
    return "INT16";
  case WatchDataType::INT32:
    return "INT32";
  case WatchDataType::INT64:
    return "INT64";
  case WatchDataType::FLOAT32:
    return "FLOAT32";
  case WatchDataType::FLOAT64:
    return "FLOAT64";
  case WatchDataType::RAW:
    return "RAW";
  }
  return "UNKNOWN";
}

/**
 * @brief Get the byte width of a WatchDataType.
 * @param t Type value.
 * @return Number of bytes, or 0 for RAW (variable).
 * @note RT-safe: O(1).
 */
[[nodiscard]] inline std::uint8_t dataTypeSize(WatchDataType t) noexcept {
  switch (t) {
  case WatchDataType::UINT8:
  case WatchDataType::INT8:
    return 1;
  case WatchDataType::UINT16:
  case WatchDataType::INT16:
    return 2;
  case WatchDataType::UINT32:
  case WatchDataType::INT32:
  case WatchDataType::FLOAT32:
    return 4;
  case WatchDataType::UINT64:
  case WatchDataType::INT64:
  case WatchDataType::FLOAT64:
    return 8;
  case WatchDataType::RAW:
    return 0;
  }
  return 0;
}

/* ----------------------------- WatchFunction ----------------------------- */

/**
 * @enum WatchFunction
 * @brief Pre-processing function applied to raw data before predicate evaluation.
 *
 * The function transforms raw watched bytes into a computed double value.
 * The predicate (GT, LT, etc.) then compares the computed value against
 * the threshold. This enables monitoring derived quantities (rate of change,
 * vector magnitude) without requiring the user to write custom code.
 *
 * Pipeline: raw bytes -> WatchFunction -> computed double -> predicate -> edge detect
 */
enum class WatchFunction : std::uint8_t {
  NONE = 0,      ///< No transform. Predicate evaluates raw bytes directly.
  DELTA = 1,     ///< |current - previous|. Absolute change since last tick.
  RATE = 2,      ///< (current - previous) / dt. Rate of change per second.
  MAGNITUDE = 3, ///< sqrt(sum of squares). Vector magnitude across consecutive fields.
  MEAN = 4,      ///< Rolling average over sampleWindow ticks.
  STALE = 5,     ///< Ticks since value last changed.
  CUSTOM = 6     ///< User-supplied compute delegate.
};

/**
 * @brief Human-readable string for WatchFunction.
 * @note RT-safe: O(1).
 */
[[nodiscard]] inline const char* toString(WatchFunction f) noexcept {
  switch (f) {
  case WatchFunction::NONE:
    return "NONE";
  case WatchFunction::DELTA:
    return "DELTA";
  case WatchFunction::RATE:
    return "RATE";
  case WatchFunction::MAGNITUDE:
    return "MAGNITUDE";
  case WatchFunction::MEAN:
    return "MEAN";
  case WatchFunction::STALE:
    return "STALE";
  case WatchFunction::CUSTOM:
    return "CUSTOM";
  }
  return "UNKNOWN";
}

/* ----------------------------- DataWatchpoint ----------------------------- */

/// Delegate signature for custom watchpoint predicates.
/// Parameters: (data pointer, data length). Returns true if predicate satisfied.
using WatchAssessDelegate = apex::concurrency::Delegate<bool, const std::uint8_t*, std::size_t>;

/// Delegate signature for custom compute functions.
/// Parameters: (data pointer, data length). Returns computed double value.
using WatchComputeDelegate = apex::concurrency::Delegate<double, const std::uint8_t*, std::size_t>;

/**
 * @struct DataWatchpoint
 * @brief Monitors a data target and fires an event on predicate match.
 *
 * Edge-triggered: fires when the predicate transitions from false to
 * true, or, with a debounce, once the predicate has held for
 * minFireCount consecutive evaluations. Either way it fires once per
 * excursion and re-arms when the predicate goes back to false.
 *
 * Compute pipeline:
 *   1. Raw bytes read from data target.
 *   2. WatchFunction transforms to computed double (or NONE for raw).
 *   3. Predicate (GT, LT, etc.) compares computed value against threshold.
 *   4. Edge detection and debounce dispatch the event once per excursion.
 *
 * When predicate is CUSTOM, the customAssess delegate is invoked instead
 * of the standard pipeline. When function is CUSTOM, the customCompute
 * delegate provides the transform step.
 *
 * @note RT-safe: No allocation.
 */
struct DataWatchpoint {
  std::uint16_t watchpointId{0};                          ///< Unique ID (0 = unassigned).
  DataTarget target{};                                    ///< What to watch.
  WatchPredicate predicate{WatchPredicate::EQ};           ///< When to fire.
  WatchDataType dataType{WatchDataType::RAW};             ///< How to interpret bytes.
  WatchFunction function{WatchFunction::NONE};            ///< Pre-processing transform.
  std::uint16_t eventId{0};                               ///< Event ID fired on trigger.
  std::array<std::uint8_t, WATCH_VALUE_SIZE> threshold{}; ///< Comparison value.
  std::array<std::uint8_t, WATCH_VALUE_SIZE>
      lastValue{};                      ///< Last readable datum (for CHANGED and STALE).
  std::uint8_t lastLen{0};              ///< Bytes of it kept in lastValue (0 = none yet).
  WatchAssessDelegate customAssess{};   ///< Custom predicate (CUSTOM mode).
  WatchComputeDelegate customCompute{}; ///< Custom compute (WatchFunction::CUSTOM).
  bool armed{false};                    ///< Active flag.
  bool lastResult{false};               ///< Previous predicate result.
  bool latched{false};                  ///< Dispatched during the current excursion.
  std::uint32_t heldCount{0};           ///< Consecutive evaluations the predicate has held.
  std::uint32_t fireCount{0};           ///< Dispatches so far.
  std::uint32_t minFireCount{
      0}; ///< Debounce: held evaluations before the one dispatch (0 = on the edge).
  std::uint16_t cadenceTicks{0}; ///< Evaluate every N ticks (0 = every tick).

  /* ---- Compute State ---- */
  double computedValue{0.0};       ///< Last computed value (for MEAN accumulation).
  double previousValue{0.0};       ///< Previous typed value (for DELTA/RATE).
  std::uint8_t magnitudeFields{1}; ///< Number of consecutive fields for MAGNITUDE (1-8).
  std::uint16_t sampleWindow{8};   ///< Window size for MEAN (ticks).
  std::uint16_t sampleCount{0};    ///< Current sample count (MEAN).
  double sampleSum{0.0};           ///< Running sum (MEAN).
  std::uint32_t staleTicks{0};     ///< Ticks since value last changed (STALE).
};

/* ----------------------------- Compute Functions ----------------------------- */

namespace detail {

/**
 * @brief One value of type T from the front of a datum, as a double.
 * @return The value; 0.0 for a datum shorter than T.
 * @note RT-safe: O(1).
 *
 * The length is checked beside the read, where the width is the type's own,
 * so the read stays inside the datum whatever path reached it.
 */
template <typename T>
[[nodiscard]] inline double readAsDouble(const std::uint8_t* data, std::size_t dataLen) noexcept {
  T value{};
  if (dataLen >= sizeof(T)) {
    std::memcpy(&value, data, sizeof(T));
  }
  return static_cast<double>(value);
}

/**
 * @brief Extract a double from raw bytes based on WatchDataType.
 * @return The value; 0.0 for a datum shorter than the type. RAW reads one byte.
 * @note RT-safe: O(1).
 */
[[nodiscard]] inline double extractDouble(const std::uint8_t* data, std::size_t dataLen,
                                          WatchDataType type) noexcept {
  switch (type) {
  case WatchDataType::UINT8:
  case WatchDataType::RAW:
    return readAsDouble<std::uint8_t>(data, dataLen);
  case WatchDataType::UINT16:
    return readAsDouble<std::uint16_t>(data, dataLen);
  case WatchDataType::UINT32:
    return readAsDouble<std::uint32_t>(data, dataLen);
  case WatchDataType::UINT64:
    return readAsDouble<std::uint64_t>(data, dataLen);
  case WatchDataType::INT8:
    return readAsDouble<std::int8_t>(data, dataLen);
  case WatchDataType::INT16:
    return readAsDouble<std::int16_t>(data, dataLen);
  case WatchDataType::INT32:
    return readAsDouble<std::int32_t>(data, dataLen);
  case WatchDataType::INT64:
    return readAsDouble<std::int64_t>(data, dataLen);
  case WatchDataType::FLOAT32:
    return readAsDouble<float>(data, dataLen);
  case WatchDataType::FLOAT64:
    return readAsDouble<double>(data, dataLen);
  }
  return 0.0;
}

/**
 * @brief Bytes a byte-wise read takes from a datum.
 * @param target Target whose byte length sets the read; 0 reads the datum as it is.
 * @param dataLen Byte count available.
 * @return The read's length, at most WATCH_VALUE_SIZE; 0 for a target that names
 *         more bytes than the datum holds.
 * @note RT-safe: O(1).
 *
 * The byte predicates (BIT_SET, BIT_CLEAR, CHANGED, RAW EQ and NE), the STALE
 * function and the kept last value all read this many bytes. A zero is a
 * refusal: the datum is not read, so no read leaves it.
 */
[[nodiscard]] inline std::size_t byteReadLen(const DataTarget& target,
                                             std::size_t dataLen) noexcept {
  // A target that names its length is the usual one, and one the datum covers.
  const std::size_t LEN = COMPAT_LIKELY(target.byteLen != 0) ? target.byteLen : dataLen;
  if (COMPAT_UNLIKELY(LEN > dataLen)) {
    return 0;
  }
  return (LEN < WATCH_VALUE_SIZE) ? LEN : WATCH_VALUE_SIZE;
}

/**
 * @brief Whether a run's bits under a mask are all set, or all clear.
 * @tparam AllSet True to ask for every masked bit set, false for none.
 * @param value Bytes to test.
 * @param mask Bits to look at, as many bytes.
 * @param bytes Length of each; not 0.
 * @return True if the masked bits are as asked in every byte.
 * @note RT-safe: O(bytes).
 *
 * Eight bytes, the run that costs most byte by byte, are tested as one
 * word. A shorter run is cheaper in the loop than in a choice of widths.
 */
template <bool AllSet>
[[nodiscard]] inline bool maskedBitsAre(const std::uint8_t* value, const std::uint8_t* mask,
                                        std::size_t bytes) noexcept {
  if (bytes == sizeof(std::uint64_t)) {
    std::uint64_t v = 0;
    std::uint64_t m = 0;
    std::memcpy(&v, value, sizeof(v));
    std::memcpy(&m, mask, sizeof(m));
    return (v & m) == (AllSet ? m : 0);
  }
  for (std::size_t i = 0; i < bytes; ++i) {
    if ((value[i] & mask[i]) != (AllSet ? mask[i] : 0)) {
      return false;
    }
  }
  return true;
}

/**
 * @brief Whether two runs of bytes are the same.
 * @param a First run.
 * @param b Second run.
 * @param bytes Length of each.
 * @return True if every byte matches.
 * @note RT-safe: O(bytes).
 *
 * The runs the byte predicates read are a field's width as a rule. Those
 * widths compare at a fixed size, which is one load a side; any other
 * length goes to the library.
 */
[[nodiscard]] inline bool sameBytes(const std::uint8_t* a, const std::uint8_t* b,
                                    std::size_t bytes) noexcept {
  switch (bytes) {
  case 1:
    return *a == *b;
  case 2:
    return std::memcmp(a, b, 2) == 0;
  case 4:
    return std::memcmp(a, b, 4) == 0;
  case 8:
    return std::memcmp(a, b, 8) == 0;
  default:
    return std::memcmp(a, b, bytes) == 0;
  }
}

/**
 * @brief Copy a run of bytes, the usual field widths at a fixed size.
 * @param dst Destination, at least `bytes` long.
 * @param src Source.
 * @param bytes Length to copy.
 * @note RT-safe: O(bytes).
 */
inline void copyBytes(std::uint8_t* dst, const std::uint8_t* src, std::size_t bytes) noexcept {
  switch (bytes) {
  case 1:
    *dst = *src;
    break;
  case 2:
    std::memcpy(dst, src, 2);
    break;
  case 4:
    std::memcpy(dst, src, 4);
    break;
  case 8:
    std::memcpy(dst, src, 8);
    break;
  default:
    std::memcpy(dst, src, bytes);
    break;
  }
}

/**
 * @brief Whether a datum is the sample a watchpoint kept last.
 * @param wp Watchpoint holding the kept sample and its length.
 * @param data Pointer to the datum.
 * @param bytes The read's length, from byteReadLen(); not 0.
 * @return True if the datum has the kept sample's length and bytes.
 * @note RT-safe: O(bytes).
 *
 * A sample is its bytes and how many there are. A whole-block target reads
 * a datum at whatever length it resolves to, so two samples can differ in
 * length; one of another length than the kept one is another sample,
 * whatever its bytes. Before any sample is kept the comparison is with
 * zeros of the datum's own length.
 */
[[nodiscard]] inline bool isLastValue(const DataWatchpoint& wp, const std::uint8_t* data,
                                      std::size_t bytes) noexcept {
  if (wp.lastLen != bytes && wp.lastLen != 0) {
    return false;
  }
  return sameBytes(data, wp.lastValue.data(), bytes);
}

} // namespace detail

/**
 * @brief Whether a datum is long enough for a watchpoint's watch function to read.
 * @param wp Watchpoint whose data type, function and field count set the read.
 * @param data Pointer to raw watched bytes.
 * @param dataLen Byte count available.
 * @return True if the function has a value to compute from.
 * @note RT-safe: O(1).
 *
 * The read is one value of the data type, or magnitudeFields of them for
 * MAGNITUDE, and at least one byte. STALE also reads the target's bytes. A
 * shorter datum has no value.
 */
[[nodiscard]] inline bool watchFunctionInputFits(const DataWatchpoint& wp, const std::uint8_t* data,
                                                 std::size_t dataLen) noexcept {
  const std::size_t WIDTH = dataTypeSize(wp.dataType);
  if (data == nullptr || dataLen == 0 || dataLen < WIDTH) {
    return false;
  }
  if (wp.function == WatchFunction::STALE) {
    return detail::byteReadLen(wp.target, dataLen) != 0;
  }
  return wp.function != WatchFunction::MAGNITUDE || dataLen >= WIDTH * wp.magnitudeFields;
}

/**
 * @brief Apply a WatchFunction to compute a derived value from raw data.
 * @param wp Watchpoint (modified: compute state updated).
 * @param data Pointer to raw watched bytes.
 * @param dataLen Byte count available.
 * @param dtSeconds Time step in seconds (for RATE function).
 * @return Computed value as double. For NONE, returns the raw typed value.
 *         0.0, with no state updated, for a datum watchFunctionInputFits()
 *         refuses.
 * @note RT-safe: O(magnitudeFields) for MAGNITUDE, O(1) otherwise.
 *
 * Updates internal state (previousValue, sampleSum, staleTicks) each call.
 * The caller compares the returned value against the threshold using the
 * standard predicate. The 0.0 of a refused datum is not a reading: a caller
 * that compares the value asks watchFunctionInputFits() first, as
 * evaluateEdge() does.
 */
inline double applyWatchFunction(DataWatchpoint& wp, const std::uint8_t* data, std::size_t dataLen,
                                 double dtSeconds = 0.01) noexcept {
  if (!watchFunctionInputFits(wp, data, dataLen)) {
    return 0.0;
  }

  const double CURRENT = detail::extractDouble(data, dataLen, wp.dataType);

  switch (wp.function) {
  case WatchFunction::NONE:
    return CURRENT;

  case WatchFunction::DELTA: {
    const double DELTA =
        (CURRENT >= wp.previousValue) ? (CURRENT - wp.previousValue) : (wp.previousValue - CURRENT);
    wp.previousValue = CURRENT;
    wp.computedValue = DELTA;
    return DELTA;
  }

  case WatchFunction::RATE: {
    const double RATE = (dtSeconds > 0.0) ? (CURRENT - wp.previousValue) / dtSeconds : 0.0;
    wp.previousValue = CURRENT;
    wp.computedValue = RATE;
    return RATE;
  }

  case WatchFunction::MAGNITUDE: {
    // Sum of squares across consecutive fields of the same data type.
    const std::uint8_t FIELD_SIZE = dataTypeSize(wp.dataType);
    if (FIELD_SIZE == 0) {
      return CURRENT;
    }
    double sumSq = 0.0;
    const std::uint8_t FIELDS =
        (wp.magnitudeFields > 0) ? wp.magnitudeFields : static_cast<std::uint8_t>(1);
    for (std::uint8_t f = 0; f < FIELDS; ++f) {
      const std::size_t OFFSET = static_cast<std::size_t>(f) * FIELD_SIZE;
      const double V = detail::extractDouble(data + OFFSET, dataLen - OFFSET, wp.dataType);
      sumSq += V * V;
    }
    // Fast inverse sqrt approximation for RT, or just use sqrt
    const double MAG = std::sqrt(sumSq);
    wp.computedValue = MAG;
    return MAG;
  }

  case WatchFunction::MEAN: {
    wp.sampleSum += CURRENT;
    ++wp.sampleCount;
    if (wp.sampleCount >= wp.sampleWindow) {
      wp.computedValue = wp.sampleSum / static_cast<double>(wp.sampleCount);
      wp.sampleSum = 0.0;
      wp.sampleCount = 0;
    }
    return wp.computedValue;
  }

  case WatchFunction::STALE: {
    // A tick without a change is a datum that is the kept sample, length and bytes.
    if (detail::isLastValue(wp, data, detail::byteReadLen(wp.target, dataLen))) {
      ++wp.staleTicks;
    } else {
      wp.staleTicks = 0;
    }
    wp.computedValue = static_cast<double>(wp.staleTicks);
    return wp.computedValue;
  }

  case WatchFunction::CUSTOM:
    if (wp.customCompute) {
      wp.computedValue = wp.customCompute(data, dataLen);
      return wp.computedValue;
    }
    return CURRENT;
  }

  return CURRENT;
}

/* ----------------------------- Evaluation ----------------------------- */

namespace detail {

/**
 * @brief Compare two typed values using a predicate.
 * @tparam T Arithmetic type.
 * @param value Pointer to current value bytes.
 * @param threshold Pointer to threshold bytes.
 * @param pred Predicate to evaluate.
 * @return True if predicate is satisfied.
 * @note RT-safe: O(1).
 */
template <typename T>
[[nodiscard]] inline bool compareTyped(const std::uint8_t* value, const std::uint8_t* threshold,
                                       WatchPredicate pred) noexcept {
  T v{};
  T t{};
  std::memcpy(&v, value, sizeof(T));
  std::memcpy(&t, threshold, sizeof(T));

  switch (pred) {
  case WatchPredicate::GT:
    return v > t;
  case WatchPredicate::LT:
    return v < t;
  case WatchPredicate::GE:
    return v >= t;
  case WatchPredicate::LE:
    return v <= t;
  case WatchPredicate::EQ:
    return v == t;
  case WatchPredicate::NE:
    return v != t;
  default:
    return false;
  }
}

/**
 * @brief compareTyped() for a datum of a known length.
 * @tparam T Arithmetic type to interpret bytes as.
 * @param value Pointer to the datum.
 * @param valueLen Readable bytes at value.
 * @param threshold Pointer to threshold bytes.
 * @param pred Predicate to apply.
 * @return False if the datum is shorter than T, which is then not read;
 *         otherwise compareTyped()'s result.
 * @note RT-safe: O(1).
 */
template <typename T>
[[nodiscard]] inline bool compareTyped(const std::uint8_t* value, std::size_t valueLen,
                                       const std::uint8_t* threshold,
                                       WatchPredicate pred) noexcept {
  return valueLen >= sizeof(T) && compareTyped<T>(value, threshold, pred);
}

/**
 * @brief Compare a computed double value against a threshold using a predicate.
 * @param computed Computed value from WatchFunction.
 * @param thresholdBytes Threshold stored as raw bytes in the watchpoint.
 * @param pred Predicate to apply.
 * @return True if predicate is satisfied.
 * @note RT-safe: O(1).
 */
[[nodiscard]] inline bool compareComputed(double computed, const std::uint8_t* thresholdBytes,
                                          WatchPredicate pred) noexcept {
  double threshold = 0.0;
  std::memcpy(&threshold, thresholdBytes, sizeof(double));

  switch (pred) {
  case WatchPredicate::GT:
    return computed > threshold;
  case WatchPredicate::LT:
    return computed < threshold;
  case WatchPredicate::GE:
    return computed >= threshold;
  case WatchPredicate::LE:
    return computed <= threshold;
  case WatchPredicate::EQ:
    return computed == threshold;
  case WatchPredicate::NE:
    return computed != threshold;
  default:
    return false;
  }
}

} // namespace detail

namespace detail {

static_assert(WatchPredicate::NE < WatchPredicate::BIT_SET &&
                  WatchPredicate::BIT_SET < WatchPredicate::BIT_CLEAR &&
                  WatchPredicate::BIT_CLEAR < WatchPredicate::CHANGED &&
                  WatchPredicate::CHANGED < WatchPredicate::CUSTOM,
              "predicateHolds() sorts the predicates by this order");

/**
 * @brief A watchpoint predicate's result for a datum that is there.
 * @param wp Watchpoint to evaluate.
 * @param data Pointer to the watched bytes; not null.
 * @param dataLen Number of bytes available at data pointer.
 * @return True if predicate is currently satisfied.
 * @note RT-safe: O(byteLen).
 *
 * The pointer is the caller's to check. The length is not: every path
 * here refuses a datum too short for what it reads, an empty one included.
 */
[[nodiscard]] inline bool predicateHolds(const DataWatchpoint& wp, const std::uint8_t* data,
                                         std::size_t dataLen) noexcept {
  const auto PRED = wp.predicate;

  // The typed comparisons are the predicates below BIT_SET: one test sends
  // them past the rest, and they pay for none of the byte predicates'
  // length work.
  if (PRED >= WatchPredicate::BIT_SET) {
    // CUSTOM: delegate-based assessment. A delegate that is not set returns false.
    if (PRED == WatchPredicate::CUSTOM) {
      return dataLen != 0 && wp.customAssess(data, dataLen);
    }

    // The byte predicates read the target's bytes. A target that names
    // more than the datum holds is not read.
    const std::size_t BYTES = byteReadLen(wp.target, dataLen);
    if (BYTES == 0) {
      return false;
    }

    // BIT_SET: (value & threshold) == threshold. BIT_CLEAR: (value & threshold) == 0.
    if (PRED <= WatchPredicate::BIT_CLEAR) {
      return (PRED == WatchPredicate::BIT_SET)
                 ? maskedBitsAre<true>(data, wp.threshold.data(), BYTES)
                 : maskedBitsAre<false>(data, wp.threshold.data(), BYTES);
    }

    // CHANGED: the datum is not the kept sample, by its bytes or by its length.
    return PRED == WatchPredicate::CHANGED && !isLastValue(wp, data, BYTES);
  }

  // Typed comparison (GT, LT, GE, LE, EQ, NE). Each reads its type's width:
  // a shorter datum is not compared.
  const std::uint8_t* const THRESHOLD = wp.threshold.data();
  switch (wp.dataType) {
  case WatchDataType::UINT8:
    return compareTyped<std::uint8_t>(data, dataLen, THRESHOLD, PRED);
  case WatchDataType::UINT16:
    return compareTyped<std::uint16_t>(data, dataLen, THRESHOLD, PRED);
  case WatchDataType::UINT32:
    return compareTyped<std::uint32_t>(data, dataLen, THRESHOLD, PRED);
  case WatchDataType::UINT64:
    return compareTyped<std::uint64_t>(data, dataLen, THRESHOLD, PRED);
  case WatchDataType::INT8:
    return compareTyped<std::int8_t>(data, dataLen, THRESHOLD, PRED);
  case WatchDataType::INT16:
    return compareTyped<std::int16_t>(data, dataLen, THRESHOLD, PRED);
  case WatchDataType::INT32:
    return compareTyped<std::int32_t>(data, dataLen, THRESHOLD, PRED);
  case WatchDataType::INT64:
    return compareTyped<std::int64_t>(data, dataLen, THRESHOLD, PRED);
  case WatchDataType::FLOAT32:
    return compareTyped<float>(data, dataLen, THRESHOLD, PRED);
  case WatchDataType::FLOAT64:
    return compareTyped<double>(data, dataLen, THRESHOLD, PRED);
  case WatchDataType::RAW: {
    // RAW: byte-level memcmp (only EQ/NE meaningful), over the target's
    // bytes as the byte predicates read them.
    const std::size_t BYTES = byteReadLen(wp.target, dataLen);
    if (BYTES == 0) {
      return false;
    }
    const int CMP = std::memcmp(data, THRESHOLD, BYTES);
    if (PRED == WatchPredicate::EQ) {
      return CMP == 0;
    }
    if (PRED == WatchPredicate::NE) {
      return CMP != 0;
    }
    return false;
  }
  }

  return false;
}

} // namespace detail

/**
 * @brief Evaluate a watchpoint predicate against live data.
 * @param wp Watchpoint to evaluate.
 * @param data Pointer to the watched bytes (already offset-adjusted).
 * @param dataLen Number of bytes available at data pointer.
 * @return True if predicate is currently satisfied.
 * @note RT-safe: O(byteLen).
 *
 * This evaluates the raw predicate result. For edge detection, use
 * evaluateEdge() which also updates lastResult and lastValue.
 */
[[nodiscard]] inline bool evaluatePredicate(const DataWatchpoint& wp, const std::uint8_t* data,
                                            std::size_t dataLen) noexcept {
  return data != nullptr && detail::predicateHolds(wp, data, dataLen);
}

/**
 * @brief Evaluate a watchpoint with edge detection and state update.
 * @param wp Watchpoint to evaluate (modified: lastResult, lastValue,
 *        lastLen, heldCount, latched, fireCount).
 * @param data Pointer to the watched bytes (already offset-adjusted).
 * @param dataLen Number of bytes available at data pointer.
 * @return True if the watchpoint should dispatch its eventId.
 * @note RT-safe: O(byteLen).
 *
 * One dispatch per excursion. With minFireCount 0 the dispatch is the
 * rising edge itself. With minFireCount N the predicate must hold for N
 * consecutive evaluations (ticks, at the default cadence) before the one
 * dispatch, which lets a noisy signal settle; the watchpoint then stays
 * quiet until the predicate goes false, which re-arms it. heldCount is
 * the run of true evaluations so far and latched records that this
 * excursion has dispatched; both clear when the predicate is false.
 * fireCount counts dispatches; a notification keeps its own invokeCount.
 *
 * A datum shorter than the read is an evaluation that is false, on the
 * direct path and through a watch function alike. The read is the data
 * type's width (for MAGNITUDE, that width for each of magnitudeFields), and
 * for the byte predicates and STALE the target's bytes. Nothing dispatches,
 * a debounced run starts over as it does on any false evaluation, and what
 * the next evaluation compares against (previous value, running sum, stale
 * count, kept last value and its length) stays as the last readable datum
 * left it.
 *
 * CHANGED and STALE compare a datum with the last readable one as a whole:
 * its bytes, up to WATCH_VALUE_SIZE of them, and how many there are. A
 * readable datum of another length than the last is a change: CHANGED is
 * true, under the same edge and debounce rules as any other change, and
 * the stale count starts over. The typed comparisons and the other watch
 * functions read the data type's width and take no part in this.
 */
inline bool evaluateEdge(DataWatchpoint& wp, const std::uint8_t* data,
                         std::size_t dataLen) noexcept {
  if (!wp.armed || data == nullptr) {
    return false;
  }

  bool result = false;

  // A datum the watch function cannot read has no value to compare and is
  // not the sample the next one is compared against.
  const bool READABLE =
      wp.function == WatchFunction::NONE || watchFunctionInputFits(wp, data, dataLen);

  if (wp.function != WatchFunction::NONE) {
    // Compute pipeline: raw -> function -> computed double -> predicate.
    result = READABLE && detail::compareComputed(applyWatchFunction(wp, data, dataLen),
                                                 wp.threshold.data(), wp.predicate);
  } else {
    // Direct pipeline: raw bytes -> predicate. The datum is there: checked above.
    result = detail::predicateHolds(wp, data, dataLen);
  }

  const bool EDGE = result && !wp.lastResult;
  wp.lastResult = result;

  // A false evaluation ends the excursion: the held run and the latch
  // clear, so the next excursion is judged afresh.
  if (!result) {
    wp.heldCount = 0;
    wp.latched = false;
  } else if (wp.heldCount < std::numeric_limits<std::uint32_t>::max()) {
    ++wp.heldCount;
  }

  // Keep the datum, bytes and length, as the last value for the CHANGED
  // predicate and the STALE function, when it was one they could read.
  if (READABLE &&
      (wp.predicate == WatchPredicate::CHANGED || wp.function == WatchFunction::STALE)) {
    const std::size_t KEPT = detail::byteReadLen(wp.target, dataLen);
    if (KEPT != 0) {
      detail::copyBytes(wp.lastValue.data(), data, KEPT);
      wp.lastLen = static_cast<std::uint8_t>(KEPT);
    }
  }

  // Without a debounce the edge is the dispatch; with one, the first
  // evaluation at which the predicate has held long enough is, and the
  // latch keeps every later evaluation of the same excursion quiet.
  const bool DISPATCH =
      (wp.minFireCount == 0U) ? EDGE : (!wp.latched && wp.heldCount >= wp.minFireCount);
  if (DISPATCH) {
    wp.latched = true;
    ++wp.fireCount;
  }
  return DISPATCH;
}

/* ----------------------------- GroupLogic ----------------------------- */

/**
 * @enum GroupLogic
 * @brief Combination logic for watchpoint groups.
 */
enum class GroupLogic : std::uint8_t {
  AND = 0, ///< All referenced watchpoints must be true.
  OR = 1   ///< Any referenced watchpoint must be true.
};

/**
 * @brief Human-readable string for GroupLogic.
 * @param g Logic value.
 * @return Static string.
 * @note RT-safe: O(1).
 */
[[nodiscard]] inline const char* toString(GroupLogic g) noexcept {
  switch (g) {
  case GroupLogic::AND:
    return "AND";
  case GroupLogic::OR:
    return "OR";
  }
  return "UNKNOWN";
}

/* ----------------------------- WatchpointGroup ----------------------------- */

/// Maximum watchpoints per group.
constexpr std::size_t WATCHPOINT_GROUP_MAX_REFS = Config::GROUP_MAX_REFS;

/// Maximum number of concurrent watchpoint groups.
constexpr std::size_t WATCHPOINT_GROUP_TABLE_SIZE = Config::GROUP_COUNT;

/// Delegate signature for custom group assessment.
/// Parameters: (array of lastResult bools per referenced watchpoint, count).
/// Returns true if the group condition is satisfied.
using GroupAssessDelegate = apex::concurrency::Delegate<bool, const bool*, std::uint8_t>;

/**
 * @struct WatchpointGroup
 * @brief Combines multiple watchpoint results with logic or custom delegate.
 *
 * References watchpoints by index into the watchpoint table. Evaluates
 * each referenced watchpoint's lastResult using AND/OR logic, or invokes
 * a custom delegate for cross-variable equations.
 *
 * Edge-triggered, same as an individual watchpoint: fires on the
 * false-to-true transition of the combined result, or, with a debounce,
 * once the combined result has held for minFireCount consecutive
 * evaluations; once per excursion, re-armed when it goes false.
 *
 * @note RT-safe: No allocation. Static sizing.
 */
struct WatchpointGroup {
  std::uint16_t groupId{0};                                    ///< Unique ID (0 = unassigned).
  std::array<std::uint16_t, WATCHPOINT_GROUP_MAX_REFS> refs{}; ///< Watchpoint IDs.
  std::uint8_t count{0};                                       ///< Active reference count.
  GroupLogic logic{GroupLogic::AND};                           ///< Built-in combination logic.
  GroupAssessDelegate customAssess{}; ///< Custom assessment (overrides logic).
  std::uint16_t eventId{0};           ///< Event ID fired on trigger.
  bool armed{false};                  ///< Active flag.
  bool lastResult{false};             ///< Previous group result.
  bool latched{false};                ///< Dispatched during the current excursion.
  std::uint32_t heldCount{0};         ///< Consecutive evaluations the combined result has held.
  std::uint32_t fireCount{0};         ///< Dispatches so far.
  std::uint32_t minFireCount{
      0}; ///< Debounce: held evaluations before the one dispatch (0 = on the edge).
};

/* ----------------------------- Group Evaluation ----------------------------- */

/**
 * @brief Evaluate a watchpoint group against the active watchpoint table.
 * @param group Group to evaluate.
 * @param table Pointer to the watchpoint table.
 * @param tableSize Number of entries in the watchpoint table.
 * @param wpIndex Optional ID-to-index lookup (nullptr = linear scan fallback).
 * @return True if the group condition is currently satisfied.
 * @note RT-safe: O(count) with index, O(count * tableSize) without.
 *
 * References watchpoints by ID. Uses the wpIdToIndex lookup for O(1)
 * ref resolution when available. Falls back to linear scan otherwise.
 */
[[nodiscard]] inline bool evaluateGroup(const WatchpointGroup& group, const DataWatchpoint* table,
                                        std::size_t tableSize,
                                        const std::uint8_t* wpIndex = nullptr) noexcept {
  if (table == nullptr || group.count == 0) {
    return false;
  }

  // Collect lastResult from referenced watchpoints
  std::array<bool, WATCHPOINT_GROUP_MAX_REFS> results{};
  for (std::uint8_t i = 0; i < group.count && i < WATCHPOINT_GROUP_MAX_REFS; ++i) {
    const std::uint16_t REF_ID = group.refs[i];
    results[i] = false;

    // ID 0 is unused/unassigned -- skip
    if (REF_ID == 0) {
      continue;
    }

    // Fast path: use ID-to-index lookup table
    if (wpIndex != nullptr && REF_ID < Config::WATCHPOINT_ID_LIMIT) {
      const std::uint8_t IDX = wpIndex[REF_ID];
      if (IDX < tableSize && table[IDX].armed) {
        results[i] = table[IDX].lastResult;
      }
      continue;
    }

    // Slow path: linear scan (when no index or ID out of range)
    for (std::size_t w = 0; w < tableSize; ++w) {
      if (table[w].armed && table[w].watchpointId == REF_ID) {
        results[i] = table[w].lastResult;
        break;
      }
    }
  }

  // Custom delegate takes priority
  if (group.customAssess) {
    return group.customAssess(results.data(), group.count);
  }

  // Built-in logic
  if (group.logic == GroupLogic::AND) {
    for (std::uint8_t i = 0; i < group.count; ++i) {
      if (!results[i]) {
        return false;
      }
    }
    return true;
  }

  // OR
  for (std::uint8_t i = 0; i < group.count; ++i) {
    if (results[i]) {
      return true;
    }
  }
  return false;
}

/**
 * @brief Evaluate a watchpoint group with edge detection and debounce.
 * @param group Group to evaluate (modified: lastResult, heldCount, latched, fireCount).
 * @param table Pointer to the watchpoint table.
 * @param tableSize Number of entries in the watchpoint table.
 * @param wpIndex Optional ID-to-index lookup (nullptr = linear scan fallback).
 * @return True if the group should dispatch its eventId: the rising edge of
 *         the combined result with minFireCount 0, otherwise the first
 *         evaluation at which the result has held for minFireCount
 *         evaluations, once per excursion.
 * @note RT-safe: O(count) with index.
 */
inline bool evaluateGroupEdge(WatchpointGroup& group, const DataWatchpoint* table,
                              std::size_t tableSize,
                              const std::uint8_t* wpIndex = nullptr) noexcept {
  if (!group.armed) {
    return false;
  }

  const bool RESULT = evaluateGroup(group, table, tableSize, wpIndex);
  const bool EDGE = RESULT && !group.lastResult;
  group.lastResult = RESULT;

  if (!RESULT) {
    group.heldCount = 0;
    group.latched = false;
  } else if (group.heldCount < std::numeric_limits<std::uint32_t>::max()) {
    ++group.heldCount;
  }

  const bool DISPATCH =
      (group.minFireCount == 0U) ? EDGE : (!group.latched && group.heldCount >= group.minFireCount);
  if (DISPATCH) {
    group.latched = true;
    ++group.fireCount;
  }
  return DISPATCH;
}

} // namespace data
} // namespace system_core

#endif // APEX_SYSTEM_CORE_DATA_WATCHPOINT_HPP
