/**
 * @file MnaSystemSparse.cpp
 * @brief Implementation of sparse MNA solver using KLU (SuiteSparse).
 */

#include "src/sim/electronics/algorithms/mna/inc/MnaSystemSparse.hpp"

#include <algorithm>
#include <atomic>
#include <cassert>
#include <cstring>

namespace sim::electronics::algorithms::mna {

namespace {

/// Reciprocal pivot growth below which a kept pivot order is given up: the
/// square root of a double's epsilon. A chosen threshold on KLU's growth
/// measure, not a bound on the error of a solution.
constexpr double KEPT_ORDER_GROWTH_FLOOR = 1.4901161193847656e-08;

/// The next system's serial(). Counted for the process, from 1, so that 0
/// stands for no system.
std::uint64_t nextSerial() noexcept {
  static std::atomic<std::uint64_t> next{1};
  return next.fetch_add(1, std::memory_order_relaxed);
}

} // namespace

/* ----------------------------- Constructor ----------------------------- */

MnaSystemSparse::MnaSystemSparse(std::size_t netCount)
    : netCount_(netCount), serial_(nextSerial()), I_(netCount, 0.0) {
  // Reserve for ~4 entries per net (typical for circuit matrices: each
  // transistor stamps 3-5 entries, and most circuits have more transistors
  // than nets). The vector retains capacity across clear() calls, so this
  // only matters for the first factorize, which also sizes the list the
  // factors' stamps are set aside into.
  triplets_.reserve(netCount * 4);
  klu_defaults(&kluCommon_);
}

MnaSystemSparse::~MnaSystemSparse() { freeKluFactors(); }

void MnaSystemSparse::freeKluFactors() {
  if (kluNumeric_ != nullptr) {
    klu_free_numeric(&kluNumeric_, &kluCommon_);
    kluNumeric_ = nullptr;
  }
  if (kluSymbolic_ != nullptr) {
    klu_free_symbolic(&kluSymbolic_, &kluCommon_);
    kluSymbolic_ = nullptr;
  }
  analysisCurrent_ = false;
  stampsAreFactors_ = false;
  factoredTripletsHeld_ = false;
  factoredEntriesHeld_ = false;
  factorized_ = false;
}

bool MnaSystemSparse::kluSolve(double* rhsSolution, std::size_t dim) {
  int ok = klu_solve(kluSymbolic_, kluNumeric_, static_cast<int>(dim), 1, rhsSolution, &kluCommon_);
  return ok != 0;
}

/* ----------------------------- Stamping ----------------------------- */

namespace {
inline std::int64_t packRowCol(int row, int col) noexcept {
  return (static_cast<std::int64_t>(static_cast<std::uint32_t>(row)) << 32) |
         static_cast<std::uint32_t>(col);
}
} // namespace

void MnaSystemSparse::addConductance(NetID a, NetID b, double g) {
  assert(a < netCount_ && b < netCount_);
  auto ia = static_cast<int>(a);
  auto ib = static_cast<int>(b);
  // With both ends on one net there is no current, whatever the net's voltage.
  if (a != b) {
    triplets_.push_back({ia, ia, g});
    triplets_.push_back({ib, ib, g});
    triplets_.push_back({ia, ib, -g});
    triplets_.push_back({ib, ia, -g});
  }
}

void MnaSystemSparse::addMatrixEntry(NetID row, NetID col, double value) {
  assert(row < netCount_ && col < netCount_);
  triplets_.push_back({static_cast<int>(row), static_cast<int>(col), value});
}

MnaSystemSparse::EntryId MnaSystemSparse::declareEntry(NetID row, NetID col) {
  assert(row < netCount_ && col < netCount_);
  if (row == 0 || col == 0) {
    return 0;
  }
  const std::int64_t KEY = packRowCol(static_cast<int>(row), static_cast<int>(col));
  const auto FOUND = entryIndex_.find(KEY);
  if (FOUND != entryIndex_.end()) {
    return FOUND->second;
  }
  const auto ENTRY = static_cast<EntryId>(entryValue_.size());
  entryValue_.push_back(0.0);
  entryRow_.push_back(static_cast<int>(row));
  entryCol_.push_back(static_cast<int>(col));
  entryIndex_.emplace(KEY, ENTRY);
  return ENTRY;
}

MnaSystemSparse::ConductanceEntries MnaSystemSparse::declareConductance(NetID a, NetID b) {
  assert(a < netCount_ && b < netCount_);
  if (a == b) {
    // A conductance from a net to itself stamps nothing: its four entries
    // are the one that takes stamps and discards them.
    return {0, 0, 0, 0};
  }
  return {declareEntry(a, a), declareEntry(b, b), declareEntry(a, b), declareEntry(b, a)};
}

std::size_t MnaSystemSparse::addVoltageSource(NetID pos, NetID neg, double v) {
  assert(pos < netCount_ && neg < netCount_);
  vsources_.push_back({pos, neg, v});
  return vsources_.size() - 1;
}

/* ----------------------------- Matrix Build ----------------------------- */

inline bool MnaSystemSparse::patternMatchesCached() const noexcept {
  if (!cscPatternCached_) {
    return false;
  }
  if (tripletToCscIdx_.size() != triplets_.size()) {
    return false;
  }
  if (entryToCscIdx_.size() != entryValue_.size()) {
    return false; // An entry was declared since the pattern was recorded.
  }
  if (vsourceCscIdx_.size() != vsources_.size() * 4) {
    return false;
  }
  const std::size_t N_TRIP = triplets_.size();
  const CooEntry* TRIP = triplets_.data();
  const std::int64_t* CACHED = cachedRowCol_.data();
  for (std::size_t i = 0; i < N_TRIP; ++i) {
    if (packRowCol(TRIP[i].row, TRIP[i].col) != CACHED[i]) {
      return false;
    }
  }
  const std::size_t N_VS = vsources_.size();
  const auto* VS = vsources_.data();
  const std::int64_t* CACHED_VS = cachedVsourceRc_.data();
  for (std::size_t i = 0; i < N_VS; ++i) {
    if (packRowCol(static_cast<int>(VS[i].pos), static_cast<int>(VS[i].neg)) != CACHED_VS[i]) {
      return false;
    }
  }
  return true;
}

void MnaSystemSparse::buildCscFromCachedPattern() {
  // Zero only the value array; pattern (cscAp_/cscAi_) is unchanged.
  std::fill(cscAx_.begin(), cscAx_.end(), 0.0);

  // Scatter triplet values via the pre-recorded mapping.
  const std::size_t N_TRIP = triplets_.size();
  const int* MAP = tripletToCscIdx_.data();
  const CooEntry* TRIP = triplets_.data();
  double* AX = cscAx_.data();
  for (std::size_t i = 0; i < N_TRIP; ++i) {
    int slot = MAP[i];
    if (slot >= 0) {
      AX[slot] += TRIP[i].value;
    }
  }

  // Declared entries, each at its recorded slot.
  const std::size_t N_ENTRY = entryValue_.size();
  const int* ENTRY_MAP = entryToCscIdx_.data();
  const double* ENTRY_VALUE = entryValue_.data();
  for (std::size_t i = 1; i < N_ENTRY; ++i) {
    AX[ENTRY_MAP[i]] += ENTRY_VALUE[i];
  }

  // Scatter voltage-source stamps (always +/- 1.0; written, not accumulated,
  // since each vsource produces unique (row,col) pairs outside the triplet set).
  const std::size_t N_VS = vsources_.size();
  for (std::size_t i = 0; i < N_VS; ++i) {
    int posRow = vsourceCscIdx_[4 * i + 0]; // (pos, vsRow) = 1.0
    int posSym = vsourceCscIdx_[4 * i + 1]; // (vsRow, pos) = 1.0
    int negRow = vsourceCscIdx_[4 * i + 2]; // (neg, vsRow) = -1.0
    int negSym = vsourceCscIdx_[4 * i + 3]; // (vsRow, neg) = -1.0
    if (posRow >= 0)
      AX[posRow] = 1.0;
    if (posSym >= 0)
      AX[posSym] = 1.0;
    if (negRow >= 0)
      AX[negRow] = -1.0;
    if (negSym >= 0)
      AX[negSym] = -1.0;
  }

  // Ground diagonal entry {0,0,1.0}.
  if (groundCscIdx_ >= 0) {
    AX[groundCscIdx_] = 1.0;
  }
}

void MnaSystemSparse::recordCscPattern() {
  // Binary-search each triplet's (row,col) in cscAi_[cscAp_[col]..cscAp_[col+1]).
  // buildCsc filters (row==0 || col==0), so those triplets get -1.
  const std::size_t N_TRIP = triplets_.size();
  tripletToCscIdx_.resize(N_TRIP);
  cachedRowCol_.resize(N_TRIP);
  for (std::size_t i = 0; i < N_TRIP; ++i) {
    int row = triplets_[i].row;
    int col = triplets_[i].col;
    cachedRowCol_[i] = packRowCol(row, col);
    if (row == 0 || col == 0) {
      tripletToCscIdx_[i] = -1;
      continue;
    }
    int start = cscAp_[col];
    int end = cscAp_[col + 1];
    auto it = std::lower_bound(cscAi_.begin() + start, cscAi_.begin() + end, row);
    tripletToCscIdx_[i] = static_cast<int>(it - cscAi_.begin());
  }

  // Declared entries: every one is off the ground row and column.
  const std::size_t N_ENTRY = entryValue_.size();
  entryToCscIdx_.assign(N_ENTRY, -1);
  for (std::size_t i = 1; i < N_ENTRY; ++i) {
    const int START = cscAp_[entryCol_[i]];
    const int END = cscAp_[entryCol_[i] + 1];
    auto it = std::lower_bound(cscAi_.begin() + START, cscAi_.begin() + END, entryRow_[i]);
    entryToCscIdx_[i] = static_cast<int>(it - cscAi_.begin());
  }

  // Record voltage-source slots (4 per vsource, each -1 if pos/neg == 0).
  const std::size_t N_VS = vsources_.size();
  const std::size_t N = netCount_;
  vsourceCscIdx_.resize(4 * N_VS);
  cachedVsourceRc_.resize(N_VS);
  for (std::size_t i = 0; i < N_VS; ++i) {
    int pos = static_cast<int>(vsources_[i].pos);
    int neg = static_cast<int>(vsources_[i].neg);
    int vsRow = static_cast<int>(N + i);
    cachedVsourceRc_[i] = packRowCol(pos, neg);
    auto lookup = [&](int row, int col) -> int {
      int start = cscAp_[col];
      int end = cscAp_[col + 1];
      auto it = std::lower_bound(cscAi_.begin() + start, cscAi_.begin() + end, row);
      return static_cast<int>(it - cscAi_.begin());
    };
    vsourceCscIdx_[4 * i + 0] = (pos != 0) ? lookup(pos, vsRow) : -1;
    vsourceCscIdx_[4 * i + 1] = (pos != 0) ? lookup(vsRow, pos) : -1;
    vsourceCscIdx_[4 * i + 2] = (neg != 0) ? lookup(neg, vsRow) : -1;
    vsourceCscIdx_[4 * i + 3] = (neg != 0) ? lookup(vsRow, neg) : -1;
  }

  // Ground diagonal {0,0,1.0} lives at cscAp_[0].
  if (!cscAp_.empty()) {
    int start = cscAp_[0];
    int end = cscAp_[1];
    auto it = std::lower_bound(cscAi_.begin() + start, cscAi_.begin() + end, 0);
    groundCscIdx_ =
        (it != cscAi_.begin() + end && *it == 0) ? static_cast<int>(it - cscAi_.begin()) : -1;
  } else {
    groundCscIdx_ = -1;
  }

  cscPatternCached_ = true;
}

void MnaSystemSparse::buildCsc() {
  if (patternMatchesCached()) {
    buildCscFromCachedPattern();
    return;
  }

  // The pattern is built anew: the symbolic analysis describes the previous one.
  analysisCurrent_ = false;

  std::size_t n = netCount_;
  std::size_t m = vsources_.size();
  int dim = static_cast<int>(n + m);

  // Collect augmented COO entries (persistent vector avoids reallocation).
  augCoo_.clear();
  augCoo_.reserve(triplets_.size() + entryValue_.size() + 4 * m + 1);

  for (const auto& t : triplets_) {
    if (t.row != 0 && t.col != 0) {
      augCoo_.push_back(t);
    }
  }

  // Declared entries belong to the pattern whatever their value.
  for (std::size_t i = 1; i < entryValue_.size(); ++i) {
    augCoo_.push_back({entryRow_[i], entryCol_[i], entryValue_[i]});
  }

  // Voltage source stamps (skip ground-connected)
  for (std::size_t i = 0; i < m; ++i) {
    const auto& VS = vsources_[i];
    auto vsRow = static_cast<int>(n + i);
    auto posInt = static_cast<int>(VS.pos);
    auto negInt = static_cast<int>(VS.neg);
    if (VS.pos != 0) {
      augCoo_.push_back({posInt, vsRow, 1.0});
      augCoo_.push_back({vsRow, posInt, 1.0});
    }
    if (VS.neg != 0) {
      augCoo_.push_back({negInt, vsRow, -1.0});
      augCoo_.push_back({vsRow, negInt, -1.0});
    }
  }

  augCoo_.push_back({0, 0, 1.0});

  std::size_t nnzRaw = augCoo_.size();

  // Counting sort CSC construction: O(nnz + dim) instead of O(nnz log nnz).
  // Count entries per column.
  cscAp_.assign(dim + 2, 0);
  for (std::size_t i = 0; i < nnzRaw; ++i) {
    cscAp_[augCoo_[i].col + 1]++;
  }

  // Prefix sum -> column pointers (pre-merge).
  for (int c = 0; c < dim; ++c) {
    cscAp_[c + 1] += cscAp_[c];
  }

  // Scatter entries into CSC arrays using column offsets.
  cscAi_.resize(nnzRaw);
  cscAx_.resize(nnzRaw);
  colWork_.assign(cscAp_.begin(), cscAp_.begin() + dim);
  for (std::size_t i = 0; i < nnzRaw; ++i) {
    int pos = colWork_[augCoo_[i].col]++;
    cscAi_[pos] = augCoo_[i].row;
    cscAx_[pos] = augCoo_[i].value;
  }

  // Per-column insertion sort by row + merge duplicates.
  std::size_t writePos = 0;
  for (int c = 0; c < dim; ++c) {
    int colStart = cscAp_[c];
    int colEnd = cscAp_[c + 1];

    // Insertion sort within column (typically 2-5 entries).
    for (int j = colStart + 1; j < colEnd; ++j) {
      int keyRow = cscAi_[j];
      double keyVal = cscAx_[j];
      int k = j - 1;
      while (k >= colStart && cscAi_[k] > keyRow) {
        cscAi_[k + 1] = cscAi_[k];
        cscAx_[k + 1] = cscAx_[k];
        --k;
      }
      cscAi_[k + 1] = keyRow;
      cscAx_[k + 1] = keyVal;
    }

    // Update column pointer and merge duplicates (same row -> sum values).
    cscAp_[c] = static_cast<int>(writePos);
    for (int j = colStart; j < colEnd; ++j) {
      if (writePos > 0 && cscAi_[writePos - 1] == cscAi_[j] &&
          static_cast<int>(writePos - 1) >= cscAp_[c]) {
        cscAx_[writePos - 1] += cscAx_[j];
      } else {
        cscAi_[writePos] = cscAi_[j];
        cscAx_[writePos] = cscAx_[j];
        ++writePos;
      }
    }
  }
  cscAp_[dim] = static_cast<int>(writePos);

  recordCscPattern();
}

void MnaSystemSparse::buildRhsVector() {
  std::size_t n = netCount_;
  std::size_t m = vsources_.size();
  std::size_t dim = n + m;

  // The loops below overwrite the whole right-hand side: the net currents,
  // then the sources' voltages. A vector kept at its size therefore needs
  // no fill first; resize() initializes only the elements it adds.
  b_.resize(dim);

  for (std::size_t i = 0; i < n; ++i) {
    b_[i] = I_[i];
  }

  for (std::size_t i = 0; i < m; ++i) {
    b_[n + i] = vsources_[i].v;
  }

  b_[0] = 0.0;
}

/* ----------------------------- Factorize ----------------------------- */

bool MnaSystemSparse::factorize(GrowthCheck check) {
  buildCsc();
  buildRhsVector();
  // A solve copies the right-hand side here. Sized now, solveInto() allocates
  // nothing; solve() still allocates the vectors it returns.
  x_.resize(b_.size());

  // A pattern other than the analysed one (stamps moved, a voltage source
  // added or removed) needs its own analysis, and leaves no factor to reuse.
  if (!analysisCurrent_ && !analyze()) {
    return false;
  }

  // The analysed pattern and a numeric factor to start from: `klu_refactor`
  // keeps the pivot order and redoes the numeric work only. This is every
  // Newton iteration after the first, where the structure is stable and the
  // values change.
  if (kluNumeric_ != nullptr && klu_refactor(cscAp_.data(), cscAi_.data(), cscAx_.data(),
                                             kluSymbolic_, kluNumeric_, &kluCommon_) != 0) {
    growthUnmeasured_ = check == GrowthCheck::LATER;
    if (growthUnmeasured_ || keptOrderSuits()) {
      // The values of declared entries are not copied on this path, which a
      // Newton iteration takes every time: tripletsMatch() then has nothing
      // to hold them against.
      factoredEntriesHeld_ = false;
      markFactorized();
      return true;
    }
  }

  // No numeric factor, or a pivot order given up for these values (a zero
  // pivot, a growth that cannot be measured or is below the floor): pivot
  // anew.
  return factorNumeric();
}

bool MnaSystemSparse::confirmFactors() {
  if (!growthUnmeasured_) {
    return true;
  }
  // The matrix the factors were computed from is still in the CSC arrays:
  // only the next factorize() writes them.
  growthUnmeasured_ = false;
  if (keptOrderSuits()) {
    return true;
  }
  klu_free_numeric(&kluNumeric_, &kluCommon_);
  kluNumeric_ = nullptr;
  factorized_ = false;
  stampsAreFactors_ = false;
  factoredTripletsHeld_ = false;
  factoredEntriesHeld_ = false;
  return false;
}

bool MnaSystemSparse::keptOrderSuits() {
  // `klu_refactor` succeeds with any nonzero pivot. KLU's reciprocal pivot
  // growth is the smallest ratio, over the columns of each diagonal block of
  // the row-scaled matrix, of the block's largest entry in a column to U's
  // largest in it: a small value warns that U grew under this pivot order.
  // The order is given up when the measurement fails or the ratio is below
  // the floor. The floor is a heuristic: it bounds neither the condition
  // number nor the error of a solution.
  if (klu_rgrowth(cscAp_.data(), cscAi_.data(), cscAx_.data(), kluSymbolic_, kluNumeric_,
                  &kluCommon_) == 0) {
    return false;
  }
  return kluCommon_.rgrowth >= KEPT_ORDER_GROWTH_FLOOR;
}

void MnaSystemSparse::markFactorized() {
  factorized_ = true;
  stampsAreFactors_ = true;
  factoredCount_ = triplets_.size();
  // Room for the list to be set aside and stamped again without allocating.
  factoredTriplets_.reserve(triplets_.capacity());
}

bool MnaSystemSparse::analyze() {
  freeKluFactors();

  auto dim = static_cast<int>(netCount_ + vsources_.size());
  kluSymbolic_ = klu_analyze(dim, cscAp_.data(), cscAi_.data(), &kluCommon_);
  analysisCurrent_ = kluSymbolic_ != nullptr;
  return analysisCurrent_;
}

bool MnaSystemSparse::factorNumeric() {
  if (kluNumeric_ != nullptr) {
    klu_free_numeric(&kluNumeric_, &kluCommon_);
    kluNumeric_ = nullptr;
  }
  stampsAreFactors_ = false;
  factoredTripletsHeld_ = false;
  factoredEntriesHeld_ = false;
  growthUnmeasured_ = false;

  // KLU returns no factor for a singular matrix.
  kluNumeric_ = klu_factor(cscAp_.data(), cscAi_.data(), cscAx_.data(), kluSymbolic_, &kluCommon_);
  if (kluNumeric_ == nullptr) {
    factorized_ = false;
    return false;
  }

  factoredEntryValue_ = entryValue_;
  factoredEntriesHeld_ = true;
  markFactorized();
  return true;
}

bool MnaSystemSparse::tripletsMatch() const {
  // Factors whose growth is unmeasured are not offered for another
  // right-hand side: the factorize() that follows measures or pivots anew.
  if (growthUnmeasured_) {
    return false;
  }

  // A voltage source's nets place rows and columns of the matrix; its value
  // is in the right-hand side only. cachedVsourceRc_ holds the sources of the
  // pattern last built, which is the pattern of the factors in hand.
  if (vsources_.size() != cachedVsourceRc_.size()) {
    return false;
  }
  for (std::size_t i = 0; i < vsources_.size(); ++i) {
    if (packRowCol(static_cast<int>(vsources_[i].pos), static_cast<int>(vsources_[i].neg)) !=
        cachedVsourceRc_[i]) {
      return false;
    }
  }

  // Declared entries hold values of the matrix as the stamps do. Index 0
  // collects discarded stamps and is not part of it.
  if (entryValue_.size() > 1 &&
      (!factoredEntriesHeld_ || entryValue_.size() != factoredEntryValue_.size() ||
       !std::equal(entryValue_.begin() + 1, entryValue_.end(), factoredEntryValue_.begin() + 1))) {
    return false;
  }

  // Still the list the factors were computed from: nothing was added to it.
  if (stampsAreFactors_) {
    return triplets_.size() == factoredCount_;
  }
  if (!factoredTripletsHeld_ || triplets_.size() != factoredTriplets_.size()) {
    return false;
  }
  for (std::size_t i = 0; i < triplets_.size(); ++i) {
    if (triplets_[i].row != factoredTriplets_[i].row ||
        triplets_[i].col != factoredTriplets_[i].col ||
        triplets_[i].value != factoredTriplets_[i].value) {
      return false;
    }
  }
  return true;
}

void MnaSystemSparse::updateRhs() {
  buildRhsVector();
  factorized_ = true;
}

/* ----------------------------- Solve ----------------------------- */

MnaResultSparse MnaSystemSparse::solve() {
  MnaResultSparse result;

  if (!factorized_) {
    result.errorMessage = "Matrix not factorized. Call factorize() first.";
    return result;
  }

  std::size_t n = netCount_;
  std::size_t m = vsources_.size();
  std::size_t dim = n + m;

  x_ = b_;
  if (!kluSolve(x_.data(), dim)) {
    result.errorMessage = "KLU solve failed.";
    return result;
  }

  result.nodeVoltages.resize(n);
  result.branchCurrents.resize(m);

  for (std::size_t i = 0; i < n; ++i) {
    result.nodeVoltages[i] = x_[i];
  }

  for (std::size_t i = 0; i < m; ++i) {
    result.branchCurrents[i] = x_[n + i];
  }

  result.success = true;
  return result;
}

bool MnaSystemSparse::solveInto(double* nodeVoltages, double* branchCurrents) {
  if (!factorized_) {
    return false;
  }

  std::size_t n = netCount_;
  std::size_t m = vsources_.size();
  std::size_t dim = n + m;

  x_ = b_;
  if (!kluSolve(x_.data(), dim)) {
    return false;
  }

  for (std::size_t i = 0; i < n; ++i) {
    nodeVoltages[i] = x_[i];
  }

  for (std::size_t i = 0; i < m; ++i) {
    branchCurrents[i] = x_[n + i];
  }

  return true;
}

/* ----------------------------- Cached Solve ----------------------------- */

void MnaSystemSparse::computeMatvec(const double* x, double* ax, std::size_t dim) const {
  std::size_t n = netCount_;
  std::size_t m = vsources_.size();

  std::memset(ax, 0, dim * sizeof(double));

  for (const auto& t : triplets_) {
    ax[t.row] += t.value * x[t.col];
  }

  for (std::size_t i = 1; i < entryValue_.size(); ++i) {
    ax[entryRow_[i]] += entryValue_[i] * x[entryCol_[i]];
  }

  for (std::size_t i = 0; i < m; ++i) {
    const auto& VS = vsources_[i];
    std::size_t vsRow = n + i;
    ax[VS.pos] += x[vsRow];
    ax[VS.neg] -= x[vsRow];
    ax[vsRow] += x[VS.pos];
    ax[vsRow] -= x[VS.neg];
  }

  if (n > 0) {
    ax[0] = x[0];
  }
}

bool MnaSystemSparse::solveCached(const double* rhs, double* dx, std::size_t dim) {
  if (!factorized_) {
    return false;
  }

  std::memcpy(dx, rhs, dim * sizeof(double));
  return kluSolve(dx, dim);
}

/* ----------------------------- Clear ----------------------------- */

inline void MnaSystemSparse::keepFactorsList() {
  // The list being cleared is the one the factors in hand were computed
  // from: it is kept, by exchange and without a copy, for tripletsMatch() to
  // hold the next stamps against. Anything stamped after the factorization
  // is not part of it.
  if (stampsAreFactors_) {
    triplets_.resize(factoredCount_);
    triplets_.swap(factoredTriplets_);
    factoredTripletsHeld_ = true;
    stampsAreFactors_ = false;
  }
}

inline void MnaSystemSparse::clearToNothing() {
  keepFactorsList();
  triplets_.clear();
  // Index 0 collects discarded stamps. A system with no declared entry has
  // only that one to zero, without a call to fill a range.
  entryValue_.front() = 0.0;
  if (entryValue_.size() > 1) {
    std::fill(entryValue_.begin() + 1, entryValue_.end(), 0.0);
  }
  std::fill(I_.begin(), I_.end(), 0.0);
  vsources_.clear();
}

void MnaSystemSparse::clear() {
  clearToNothing();
  factorized_ = false;
}

void MnaSystemSparse::clearStamps() {
  // factorized_ is left as it is: the factors in hand stay usable for a
  // back-solve while the stamps are rebuilt.
  clearToNothing();
}

void MnaSystemSparse::holdStampsAsStart() {
  startTriplets_ = triplets_;
  startEntryValue_ = entryValue_;
  startI_ = I_;
  startVsources_ = vsources_;
  startHeld_ = true;
}

void MnaSystemSparse::clearToStart() {
  factorized_ = false;
  if (!startHeld_) {
    clearToNothing();
    return;
  }
  keepFactorsList();
  // Entries are only ever added: those declared since the hold lie after
  // the held ones and start from zero.
  triplets_ = startTriplets_;
  const auto HELD_END =
      std::copy(startEntryValue_.begin(), startEntryValue_.end(), entryValue_.begin());
  std::fill(HELD_END, entryValue_.end(), 0.0);
  std::copy(startI_.begin(), startI_.end(), I_.begin());
  vsources_ = startVsources_;
}

} // namespace sim::electronics::algorithms::mna
