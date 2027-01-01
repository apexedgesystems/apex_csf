#ifndef APEX_TRANSIENTSOLVER_TPP
#define APEX_TRANSIENTSOLVER_TPP
/**
 * @file TransientSolver.tpp
 * @brief TransientSolver implementation.
 */

#include "src/sim/electronics/algorithms/transient/inc/TransientSolver.hpp"

namespace sim::electronics::algorithms::transient {

/* ----------------------------- Construction ----------------------------- */

inline TransientSolver::TransientSolver(std::size_t netCount)
    : netCount_(netCount), prevVoltages_(netCount, 0.0) {
  // Room for the nets and SOURCE_ROOM voltage sources, so that the matrix
  // and factor storage of a circuit within that does not grow. A circuit
  // with more sources gets its room at its first step. A dense step still
  // allocates at every call: it builds the system it stamps into anew.
  workspace_.prepare(netCount + SOURCE_ROOM);

  // Pre-allocate factorized workspace for cached LU
  factorizedWs_.prepare(netCount + SOURCE_ROOM);

  // CUDA workspace is lazy-initialized on setCuda(true) to avoid
  // paying cusolverDnCreate + cublasCreate_v2 overhead (~2ms) when
  // using sparse or CPU-only solve paths.
}

/* ----------------------------- Reset ----------------------------- */

inline void TransientSolver::reset() noexcept {
  time_ = 0.0;
  stepCount_ = 0;
  failedStepCount_ = 0;
  newtonIterationCount_ = 0;
  unconvergedStepCount_ = 0;
  unsettledNet_ = 0;
  unsettledVolts_ = 0.0;
  rejectedAttemptCount_ = 0;
  voltageStepRejectionCount_ = 0;
  firstAttempt_ = 0.0;
  companions_.reset();
  std::fill(prevVoltages_.begin(), prevVoltages_.end(), 0.0);
  invalidateCache();
}

/* ----------------------------- Stamp Callback Dispatch ----------------------------- */

inline void TransientSolver::invokeStampCallback(MnaSystem& mna, double time) {
  if (statefulStampCallback_) {
    statefulStampCallback_(mna, time, prevVoltages_);
  } else if (stampCallback_) {
    stampCallback_(mna, time);
  }
}

/* ----------------------------- DC Operating Point ----------------------------- */

inline TransientStatus TransientSolver::computeDC(TransientState& state) {
  state.resize(netCount_, 0);
  state.time = 0.0;

  // For DC: capacitors are open (no current), inductors are shorted (no voltage)

  // Use sparse solver for DC if sparse mode is enabled
  if (useSparse_ && statefulStampCallbackSparse_) {
    MnaSystemSparse sparseDc(netCount_);

    statefulStampCallbackSparse_(sparseDc, 0.0, prevVoltages_);

    // An inductor at rest: a conductance large beside the circuit's.
    for (std::size_t i = 0; i < companions_.inductorCount(); ++i) {
      const auto& IND = companions_.inductor(i);
      sparseDc.addConductance(IND.posNet, IND.negNet, OPERATING_POINT_INDUCTOR_SIEMENS);
    }

    if (!sparseDc.factorize()) {
      return TransientStatus::ERROR_DC_FAILED;
    }

    std::size_t n = netCount_;
    std::size_t m = sparseDc.voltageSourceCount();
    state.nodeVoltages.resize(n);
    state.branchCurrents.resize(m);

    if (!sparseDc.solveInto(state.nodeVoltages.data(), state.branchCurrents.data())) {
      return TransientStatus::ERROR_DC_FAILED;
    }
  } else {
    // Dense path: stamp into MnaSystem
    MnaSystem mna(netCount_);

    invokeStampCallback(mna, 0.0);

    // An inductor at rest: a conductance large beside the circuit's.
    for (std::size_t i = 0; i < companions_.inductorCount(); ++i) {
      const auto& IND = companions_.inductor(i);
      mna.addConductance(IND.posNet, IND.negNet, OPERATING_POINT_INDUCTOR_SIEMENS);
    }

    MnaResult result = mna.solve();

    if (!result.success) {
      return TransientStatus::ERROR_DC_FAILED;
    }

    state.nodeVoltages = std::move(result.nodeVoltages);
    state.branchCurrents = std::move(result.branchCurrents);
  }

  // Track previous voltages for stateful stamp callbacks
  prevVoltages_ = state.nodeVoltages;

  // Initialize companions from DC solution
  companions_.initializeFromDC(state.nodeVoltages, OPERATING_POINT_INDUCTOR_SIEMENS);

  return TransientStatus::SUCCESS;
}

/* ----------------------------- Single Step ----------------------------- */

inline TransientStatus TransientSolver::solveOperatingPointStage(double gmin,
                                                                 std::vector<double>& iterate,
                                                                 std::vector<double>& branch) {
  const std::size_t N = netCount_;
  std::vector<double> solved(N, 0.0);
  for (std::size_t iter = 0; iter < OPERATING_POINT_ITERATIONS; ++iter) {
    ++newtonIterationCount_;
    sparseMna_->clear();
    convergenceDeferred_ = false;
    statefulStampCallbackSparse_(*sparseMna_, time_, iterate);
    for (std::size_t i = 0; i < companions_.inductorCount(); ++i) {
      const auto& IND = companions_.inductor(i);
      sparseMna_->addConductance(IND.posNet, IND.negNet, OPERATING_POINT_INDUCTOR_SIEMENS);
    }
    if (gmin > 0.0) {
      for (NetID net = 1; net < N; ++net) {
        sparseMna_->addConductance(net, 0, gmin);
      }
    }
    if (!sparseMna_->factorize()) {
      return TransientStatus::ERROR_DC_FAILED;
    }
    branch.resize(sparseMna_->voltageSourceCount());
    if (!sparseMna_->solveInto(solved.data(), branch.data()) ||
        !allFinite(branch.data(), branch.size())) {
      return TransientStatus::ERROR_DC_FAILED;
    }

    // Settling is judged by the solve as it came out. The move limit only
    // shapes the iterate that follows: a net the limit holds back has not
    // settled, however small the limit makes its move and however near the
    // solve was, so what is returned is a solve and not a limited move.
    bool converged = !convergenceDeferred_;
    stageUnsettledNet_ = 0;
    stageUnsettledVolts_ = 0.0;
    for (std::size_t i = 0; i < N; ++i) {
      const double SOLVED = solved[i];
      if (!std::isfinite(SOLVED)) {
        return TransientStatus::ERROR_DC_FAILED;
      }
      const double TOL = nrRelativeTolerance_ * std::max(std::fabs(SOLVED), std::fabs(iterate[i])) +
                         nrVoltageTolerance_;
      if (std::fabs(SOLVED - iterate[i]) > TOL) {
        converged = false;
      }
      if (operatingPointMoveLimit_ > 0.0) {
        solved[i] = std::clamp(SOLVED, iterate[i] - operatingPointMoveLimit_,
                               iterate[i] + operatingPointMoveLimit_);
        if (solved[i] != SOLVED) {
          converged = false;
        }
      }
      const double MOVE = std::fabs(solved[i] - iterate[i]);
      if (MOVE > stageUnsettledVolts_) {
        stageUnsettledVolts_ = MOVE;
        stageUnsettledNet_ = i;
      }
    }
    if (converged && acceptCallback_ && !acceptCallback_(solved)) {
      converged = false;
    }
    iterate = solved;
    if (converged) {
      return TransientStatus::SUCCESS;
    }
  }
  return TransientStatus::ERROR_CONVERGENCE;
}

inline TransientStatus TransientSolver::operatingPointByGmin(double gminFloor,
                                                             std::vector<double>& solution,
                                                             std::vector<double>& branch) {
  // The first stage: ten decades above the floor.
  double gmin = gminFloor * FIRST_GMIN_FACTOR;
  TransientStatus status = solveOperatingPointStage(gmin, solution, branch);
  if (status != TransientStatus::SUCCESS) {
    return status;
  }

  // Down toward the floor, a decade at a time while stages converge. A stage
  // that does not is retried from the last solution with the square root of
  // the reduction, and the smaller reduction is kept from there on. A stage
  // whose matrix is refused at some iterate is retried the same way: the
  // iteration can wander to voltages where the linearized circuit is
  // singular on the way to a solution a shorter stride reaches.
  constexpr double SMALLEST_REDUCTION = 1.05;
  double reduction = 10.0;
  while (gmin > gminFloor) {
    const double NEXT = std::max(gmin / reduction, gminFloor);
    std::vector<double> attempt = solution;
    status = solveOperatingPointStage(NEXT, attempt, branch);
    if (status == TransientStatus::SUCCESS) {
      solution = std::move(attempt);
      gmin = NEXT;
      continue;
    }
    if (reduction <= SMALLEST_REDUCTION) {
      return status;
    }
    reduction = std::sqrt(reduction);
  }
  return TransientStatus::SUCCESS;
}

inline TransientStatus TransientSolver::operatingPointBySources(double gminFloor,
                                                                std::vector<double>& solution,
                                                                std::vector<double>& branch) {
  // With every source at nothing, every net at 0 V is the solution. From
  // there the sources are raised: by a tenth, then by twice the last stride
  // after a stage that converges and a quarter of it after one that does not.
  constexpr double FIRST_STRIDE = 0.1;
  constexpr double SMALLEST_STRIDE = 1.0e-6;
  std::fill(solution.begin(), solution.end(), 0.0);
  double reached = 0.0;
  double stride = FIRST_STRIDE;
  TransientStatus status = TransientStatus::SUCCESS;
  while (reached < 1.0) {
    const double NEXT = std::min(1.0, reached + stride);
    sourceScale_ = NEXT;
    std::vector<double> attempt = solution;
    status = solveOperatingPointStage(gminFloor, attempt, branch);
    if (status == TransientStatus::SUCCESS) {
      solution = std::move(attempt);
      reached = NEXT;
      stride *= 2.0;
      continue;
    }
    stride /= 4.0;
    if (stride < SMALLEST_STRIDE) {
      break;
    }
  }
  sourceScale_ = 1.0;
  return status;
}

inline TransientStatus TransientSolver::computeOperatingPoint(TransientState& state,
                                                              double gminFloor) {
  const std::size_t N = netCount_;
  // More starting voltages than nets are not this circuit's.
  if (!statefulStampCallbackSparse_ || !(gminFloor > 0.0) ||
      !std::isfinite(gminFloor * FIRST_GMIN_FACTOR) || prevVoltages_.size() > N) {
    return TransientStatus::ERROR_INVALID_CONFIG;
  }
  if (!sparseMna_) {
    sparseMna_ = std::make_unique<MnaSystemSparse>(netCount_);
  }
  // A net without a starting voltage starts from 0 V.
  std::vector<double> solution(N, 0.0);
  std::copy(prevVoltages_.begin(), prevVoltages_.end(), solution.begin());
  std::vector<double> branch;

  // The stages factorize matrices of their own: factors kept for a linear
  // step are gone whether or not an operating point is found.
  sparseCacheValid_ = false;
  TransientStatus status = operatingPointByGmin(gminFloor, solution, branch);
  if (status != TransientStatus::SUCCESS) {
    status = operatingPointBySources(gminFloor, solution, branch);
  }
  if (status == TransientStatus::SUCCESS) {
    // The conductance removed.
    status = solveOperatingPointStage(0.0, solution, branch);
  }
  if (status != TransientStatus::SUCCESS) {
    // The net is the one the last stage tried left furthest from settling.
    if (status == TransientStatus::ERROR_CONVERGENCE) {
      unsettledNet_ = stageUnsettledNet_;
      unsettledVolts_ = stageUnsettledVolts_;
    }
    return status;
  }

  state.resize(N, sparseMna_->voltageSourceCount());
  std::copy(solution.begin(), solution.end(), state.nodeVoltages.begin());
  std::copy(branch.begin(), branch.end(), state.branchCurrents.begin());
  state.time = time_;
  if (prevVoltages_.size() < N) {
    prevVoltages_.resize(N);
  }
  std::copy(solution.begin(), solution.end(), prevVoltages_.begin());
  companions_.initializeFromDC(state.nodeVoltages, OPERATING_POINT_INDUCTOR_SIEMENS);
  return TransientStatus::SUCCESS;
}

inline TransientStatus TransientSolver::step(double dt, TransientState& state) {
  const std::size_t ITERATIONS_BEFORE = newtonIterationCount_;
  const std::size_t UNCONVERGED_BEFORE = unconvergedStepCount_;

  // A step has a finite length that moves time forward to a finite time.
  // Zero, a negative length, one that is not a number or not finite, one
  // lost in the rounding of time() + dt and one that ends past the largest
  // time are refused with nothing stamped or solved.
  TransientStatus status = TransientStatus::ERROR_INVALID_CONFIG;
  if (std::isfinite(dt) && time_ + dt > time_ && std::isfinite(time_ + dt)) {
    // Factors are of a matrix that holds the companions' conductances: C/dt
    // and dt/L, scaled by a factor of the method that GEAR2 changes with the
    // step before. They serve a step of the same length and the same factor.
    const double FACTOR = companions_.conductanceFactor(dt, method_);

    if (useSparse_ && sparseCacheValid_ && std::fabs(dt - sparseCachedDt_) < 1e-15 * dt &&
        FACTOR == sparseCachedFactor_) {
      // Sparse cached LU path
      status = solveCachedStepSparse(dt, state);
    } else if (useCachedLU_ && factorizedWs_.isFactorized() &&
               std::fabs(dt - cachedDt_) < 1e-15 * dt && FACTOR == cachedFactor_) {
      // Dense cached LU path
      status = solveCachedStep(dt, state);
    } else {
      // Full solve path (also factorizes for next step if cached LU enabled)
      status = solveStep(dt, state);
    }
  }

  ++stepCount_;
  if (status != TransientStatus::SUCCESS) {
    ++failedStepCount_;
  }
  if (observer_ != nullptr) {
    const StepOutcome OUTCOME =
        status != TransientStatus::SUCCESS
            ? StepOutcome::FAILED
            : (unconvergedStepCount_ != UNCONVERGED_BEFORE ? StepOutcome::UNCONVERGED
                                                           : StepOutcome::CONVERGED);
    observer_->onStep(time_, dt, OUTCOME, newtonIterationCount_ - ITERATIONS_BEFORE,
                      state.nodeVoltages);
  }
  return status;
}

inline TransientStatus TransientSolver::solveStep(double dt, TransientState& state) {
  // Sparse LU path (KLU for low-fill circuits)
  if (useSparse_) {
    if (!sparseMna_) {
      sparseMna_ = std::make_unique<MnaSystemSparse>(netCount_);
    }

    std::size_t n = netCount_;

    // A Newton step holds one voltage for each net. A state or a set of
    // previous voltages with more is not this circuit's: the step is refused
    // with both as they came.
    if (alwaysReanalyze_ && (state.nodeVoltages.size() > n || prevVoltages_.size() > n)) {
      return TransientStatus::ERROR_INVALID_CONFIG;
    }

    // Resize output arrays
    if (state.nodeVoltages.size() < n) {
      state.nodeVoltages.resize(n);
    }

    // Newton-Raphson iteration for nonlinear devices (alwaysReanalyze_ path).
    // Linearize around current voltages, solve, check convergence, repeat.
    if (alwaysReanalyze_) {
      // A set of previous voltages with fewer than one for each net is
      // filled with 0 V, as the state was above.
      if (prevVoltages_.size() < n) {
        prevVoltages_.resize(n);
      }
      if (nrPrevIterV_.size() < n) {
        nrPrevIterV_.resize(n);
      }
      // The interval is covered by attempts whose lengths add up to dt: one
      // of length dt unless something shortens it. With step cutting on, an
      // attempt whose Newton loop does not converge is discarded and retried
      // at an eighth of its length: a shorter step makes each net's
      // capacitor dominate its row, which brings a state far from the
      // solution back within Newton's reach. An attempt that converges in
      // fewer than EASY_ITERATIONS doubles the next one. This is the
      // iteration-count timestep control of SPICE2.
      const double START = time_;
      const double END = START + dt;
      // No attempt but one of the whole step is shorter than twice the
      // spacing of time at the step's end. From that length up, rounding
      // cannot make an attempt leave time() or what is left of the step
      // where it was.
      const double RESOLUTION = 2.0 * END * std::numeric_limits<double>::epsilon();
      double h = dt;
      // An attempt held at its length is not lengthened by what it would
      // leave of the step: a step's first attempt under a cap, and the retry
      // of a discarded attempt at the shorter length it was cut to.
      bool held = false;
      if (firstAttempt_ > 0.0 && stepCutting_) {
        const double CAP = firstAttempt_;
        firstAttempt_ = 0.0;
        if (CAP < dt) {
          // No longer than the cap, and short of the step's end by a length
          // time resolves, so that the rest of the step is an attempt of
          // its own. A step too short to be divided so is refused.
          h = std::min(CAP, dt - RESOLUTION);
          if (h < RESOLUTION) {
            return TransientStatus::ERROR_INVALID_CONFIG;
          }
          held = true;
        }
      }
      // The floor is a fraction of the step's first attempt, so that a step
      // that starts short has as many cuts below it as one that starts whole,
      // and is no shorter than time resolves or a length can be.
      const double H_MIN =
          std::max({h * MIN_STEP_FRACTION, RESOLUTION, std::numeric_limits<double>::denorm_min()});
      // What would be left after an attempt, when shorter than this, is taken
      // with the attempt: it is rounding's leftover, not a length to solve.
      // An attempt held at its length is not lengthened, and what it leaves
      // is attempted at its own length.
      const double SLIVER = std::max(dt * SLIVER_FRACTION, RESOLUTION);
      double done = 0.0; // Of dt, covered by the attempts accepted.
      while (done < dt) {
        const double LEFT = dt - done;
        h = std::min(h, LEFT);
        if (LEFT - h < SLIVER && !held) {
          h = LEFT;
        }
        const bool LAST = h == LEFT;
        // A discarded attempt is retried at a length that is shorter than it
        // and leaves, of the step, a length time resolves. Without one the
        // attempt is the shortest there is, whatever its length.
        const auto SHORTER_IS_LEFT = [h, LEFT, RESOLUTION](double shorter) {
          return shorter < h && LEFT - shorter >= RESOLUTION;
        };
        // Where the attempt ends, in the step and on the clock. The last one
        // ends on the step's end itself, not on a sum of lengths.
        const double COVERED = LAST ? dt : done + h;
        const double NEXT = START + COVERED;
        std::copy(prevVoltages_.begin(), prevVoltages_.end(), nrPrevIterV_.begin());

        // What an attempt that is discarded gives back: the state as the
        // attempt found it, which is the last accepted attempt's or, before
        // any, what the caller passed, and the reactive elements' history
        // as the attempt found it, whatever a callback wrote to it since.
        // The solver's own voltages are the accepted ones unless a pre-batch
        // callback writes to prevVoltages(), so they are kept apart only
        // where there is one.
        const bool KEEP_ACCEPTED = static_cast<bool>(nrPreBatchCallback_);
        if (foundNodeVoltages_.size() != state.nodeVoltages.size()) {
          foundNodeVoltages_.resize(state.nodeVoltages.size());
        }
        std::copy(state.nodeVoltages.begin(), state.nodeVoltages.end(), foundNodeVoltages_.begin());
        if (foundBranchCurrents_.size() != state.branchCurrents.size()) {
          foundBranchCurrents_.resize(state.branchCurrents.size());
        }
        std::copy(state.branchCurrents.begin(), state.branchCurrents.end(),
                  foundBranchCurrents_.begin());
        if (KEEP_ACCEPTED) {
          nrAcceptedV_.assign(prevVoltages_.begin(), prevVoltages_.end());
        }
        companions_.keepHistory();
        const auto DISCARD_ATTEMPT = [this, &state, KEEP_ACCEPTED] {
          if (KEEP_ACCEPTED) {
            prevVoltages_ = nrAcceptedV_;
          }
          companions_.restoreHistory();
          std::copy(foundNodeVoltages_.begin(), foundNodeVoltages_.end(),
                    state.nodeVoltages.begin());
          state.branchCurrents.assign(foundBranchCurrents_.begin(), foundBranchCurrents_.end());
        };

        // The callback is told the attempt's length before its first iteration.
        if (nrPreBatchCallback_) {
          nrPreBatchCallback_(h);
        }

        bool converged = false;
        // An iterate whose equations cannot be factored or solved, or whose
        // solution is not finite, ends the attempt like one that did not
        // converge: a shorter attempt starts nearer the last solved state.
        // Only at the shortest is it the step's failure.
        bool unsolvable = false;
        std::size_t attemptIterations = 0;
        std::size_t furthestNet = 0;
        double furthestDelta = 0.0;

        // The reactive elements' stamps depend on the attempt's length and
        // on the last accepted state, not on the iterate: they are stamped
        // once, and every iteration starts from them. The companion set
        // holds what it stamped, and the attempt is accepted from that: a
        // callback that writes to an element while the attempt is being
        // solved changes neither its equations nor the history it leaves.
        // An accept callback that changes or adds an element asks for a
        // restart, and they are counted, stamped and held again for the
        // solve that follows. The iteration that follows the stamp finds
        // them in place; a later one clears to them. A circuit without
        // reactive elements holds nothing and clears to nothing.
        bool reactive = false;
        bool stampsInPlace = false;
        const auto HOLD_REACTIVE_STAMPS = [this, h, &reactive, &stampsInPlace] {
          sparseMna_->clear();
          reactive = companions_.capacitorCount() + companions_.inductorCount() != 0;
          if (reactive) {
            companions_.stampAllDeclaredHeld(*sparseMna_, h, method_);
            sparseMna_->holdStampsAsStart();
          }
          stampsInPlace = true;
        };
        HOLD_REACTIVE_STAMPS();
        // The count is advanced at the foot of the loop and not in its head,
        // so that a restart leaves it at nothing for the solve that follows.
        std::size_t iter = 0;
        while (iter < nrMaxIterations_) {
          ++newtonIterationCount_;
          ++attemptIterations;
          if (!stampsInPlace) {
            if (reactive) {
              sparseMna_->clearToStart();
            } else {
              sparseMna_->clear();
            }
          }
          stampsInPlace = false;
          convergenceDeferred_ = false;

          if (statefulStampCallbackSparse_) {
            statefulStampCallbackSparse_(*sparseMna_, NEXT, nrPrevIterV_);
          }

          // Only the iterate that settles is a solution, so the growth of a
          // kept pivot order is measured for its factors alone, below. The
          // last iterate allowed may be accepted unsettled: its factors are
          // measured at once.
          const bool LAST_ALLOWED = iter + 1 == nrMaxIterations_;
          if (!sparseMna_->factorize(LAST_ALLOWED ? MnaSystemSparse::GrowthCheck::NOW
                                                  : MnaSystemSparse::GrowthCheck::LATER)) {
            unsolvable = true;
            break;
          }

          std::size_t m = sparseMna_->voltageSourceCount();
          if (state.branchCurrents.size() < m) {
            state.branchCurrents.resize(m);
          }

          if (!sparseMna_->solveInto(state.nodeVoltages.data(), state.branchCurrents.data()) ||
              !allFinite(state.branchCurrents.data(), m)) {
            unsolvable = true;
            break;
          }

          // Settling is judged by the solve as it came out: every net within
          // the tolerance of the iterate it was linearized at. What follows
          // only shapes the next iterate, and an iterate it had to shape has
          // not settled, however short it made the move. Nor has one whose
          // distance from the last is not finite: a starting voltage that is
          // not a number compares as within any tolerance, and an infinite
          // one makes the tolerance infinite.
          bool moved = false;
          double maxChange = 0.0;
          for (std::size_t i = 0; i < n; ++i) {
            const double SOLVED = state.nodeVoltages[i];
            if (!std::isfinite(SOLVED)) {
              unsolvable = true;
              break;
            }
            const double CHANGE = std::fabs(SOLVED - nrPrevIterV_[i]);
            if (CHANGE > maxChange) {
              maxChange = CHANGE;
            }
            const double TOL =
                nrRelativeTolerance_ * std::max(std::fabs(SOLVED), std::fabs(nrPrevIterV_[i])) +
                nrVoltageTolerance_;
            moved = moved || CHANGE > TOL || !std::isfinite(CHANGE);
          }
          if (unsolvable) {
            break;
          }

          // The whole update is scaled down so that no net moves by more than
          // the damping voltage in one iteration: a pass transistor's two
          // ends otherwise overshoot each other. Device limiting in the
          // stamps does most of this; here is the bound for the circuit as a
          // whole.
          // A move too large for a double (two finite voltages further
          // apart than the largest one) scales to no number: the iterate is
          // then not a solve, like one the equations did not give.
          const bool DAMPED = maxChange > newtonDampingVolts_;
          if (DAMPED) {
            const double DAMP = newtonDampingVolts_ / maxChange;
            bool finite = true;
            for (std::size_t i = 0; i < n; ++i) {
              const double SHAPED =
                  nrPrevIterV_[i] + DAMP * (state.nodeVoltages[i] - nrPrevIterV_[i]);
              state.nodeVoltages[i] = SHAPED;
              finite = finite && std::isfinite(SHAPED);
            }
            if (!finite) {
              unsolvable = true;
              break;
            }
          }

          // A limiting callback may put a net anywhere: where it leaves the
          // nets is judged like the solve, and a net it leaves at no finite
          // voltage is no solve either.
          if (nrLimitCallback_) {
            nrLimitCallback_(state.nodeVoltages, nrPrevIterV_);
            bool finite = true;
            for (std::size_t i = 0; i < n; ++i) {
              const double LIMITED = state.nodeVoltages[i];
              finite = finite && std::isfinite(LIMITED);
              const double TOL =
                  nrRelativeTolerance_ * std::max(std::fabs(LIMITED), std::fabs(nrPrevIterV_[i])) +
                  nrVoltageTolerance_;
              moved = moved || std::fabs(LIMITED - nrPrevIterV_[i]) > TOL;
            }
            if (!finite) {
              unsolvable = true;
              break;
            }
          }

          // An iterate that stopped moving on factors whose growth fails the
          // measure has not settled: the factors are given up and the next
          // iteration pivots anew.
          const bool SETTLED = !moved && !DAMPED && !convergenceDeferred_ &&
                               sparseMna_->confirmFactors() &&
                               (!acceptCallback_ || acceptCallback_(state.nodeVoltages));
          const bool RESTART = restartIterations_;
          restartIterations_ = false;
          if (!SETTLED && iter + 1 == nrMaxIterations_) {
            // Out of iterations. Which net moved furthest is asked for only
            // here, so that the test above stays one pass over the nets.
            furthestDelta = 0.0;
            for (std::size_t i = 0; i < n; ++i) {
              const double DELTA = std::fabs(state.nodeVoltages[i] - nrPrevIterV_[i]);
              if (DELTA > furthestDelta) {
                furthestDelta = DELTA;
                furthestNet = i;
              }
            }
          }

          std::copy(state.nodeVoltages.begin(), state.nodeVoltages.begin() + n,
                    nrPrevIterV_.begin());

          if (RESTART && !SETTLED) {
            iter = 0;
            HOLD_REACTIVE_STAMPS();
            continue;
          }
          if (SETTLED) {
            converged = true;
            break;
          }
          ++iter;
        }
        // An attempt that did not converge, or could not be solved, is
        // discarded and retried shorter while a shorter one is left: an
        // eighth of its length, and no shorter than the floor. What is left
        // of a step can be shorter than the floor, and is then attempted
        // once at its own length.
        const double CUT = std::max(H_MIN, h / STEP_CUT_FACTOR);
        if (!converged && stepCutting_ && SHORTER_IS_LEFT(CUT)) {
          ++rejectedAttemptCount_;
          if (observer_ != nullptr) {
            observer_->onAttemptRejected(time_, h);
          }
          h = CUT;
          held = true;
          DISCARD_ATTEMPT();
          continue;
        }
        if (unsolvable) {
          DISCARD_ATTEMPT();
          state.time = time_;
          sparseCacheValid_ = false;
          return TransientStatus::ERROR_STEP_FAILED;
        }
        if (!converged) {
          if (!stepCutting_) {
            ++unconvergedStepCount_;
          }
          if (stepCutting_ || requireConvergence_) {
            // No shorter attempt is left, or none is made: the step ends at
            // the last attempt that converged, which is where it began
            // unless step cutting took part of it. The state shows the
            // voltages the solver holds, whatever its caller had written
            // into it.
            DISCARD_ATTEMPT();
            std::copy(prevVoltages_.begin(), prevVoltages_.end(), state.nodeVoltages.begin());
            state.time = time_;
            unsettledNet_ = furthestNet;
            unsettledVolts_ = furthestDelta;
            sparseCacheValid_ = false;
            return TransientStatus::ERROR_CONVERGENCE;
          }
        }

        // The furthest any net moved in this attempt. Over the bound, the
        // attempt is retried shorter in proportion to the overshoot, and no
        // shorter than the floor; with no shorter one left it is accepted
        // over the bound.
        double largestMove = 0.0;
        if (maxVoltageStep_ > 0.0 && stepCutting_) {
          for (std::size_t i = 0; i < n; ++i) {
            if (i < voltageStepIgnore_.size() && voltageStepIgnore_[i]) {
              continue;
            }
            largestMove =
                std::max(largestMove, std::fabs(state.nodeVoltages[i] - prevVoltages_[i]));
          }
          const double BOUNDED =
              largestMove > maxVoltageStep_
                  ? std::max(H_MIN,
                             h * std::clamp(0.8 * maxVoltageStep_ / largestMove, 1.0 / 16.0, 0.5))
                  : h;
          if (SHORTER_IS_LEFT(BOUNDED)) {
            ++voltageStepRejectionCount_;
            if (observer_ != nullptr) {
              observer_->onAttemptRejected(time_, h);
            }
            h = BOUNDED;
            held = true;
            DISCARD_ATTEMPT();
            continue;
          }
        }

        // Accept the attempt (converged, or out of ways to retry) and advance time
        prevVoltages_ = state.nodeVoltages;
        if (reactive) {
          companions_.updateAllHeld(state.nodeVoltages);
        }
        if (attemptAcceptedCallback_) {
          attemptAcceptedCallback_(h);
        }
        time_ = NEXT;
        done = COVERED;
        held = false;
        if (attemptIterations < EASY_ITERATIONS &&
            (maxVoltageStep_ <= 0.0 || largestMove < 0.5 * maxVoltageStep_)) {
          h *= 2.0;
        }
      }

      sparseCacheValid_ = false;
      sparseCachedDim_ = n + sparseMna_->voltageSourceCount();
      state.time = time_;

      return TransientStatus::SUCCESS;
    }

    // Linear sparse path (binary switches, constant topology)
    sparseMna_->clear();

    // Stamp static elements via sparse callback
    if (statefulStampCallbackSparse_) {
      statefulStampCallbackSparse_(*sparseMna_, time_ + dt, prevVoltages_);
    }

    // Stamp companion models for reactive elements
    companions_.stampAll(*sparseMna_, dt, method_);

    // Unchanged stamps keep their factors and take a new right-hand side.
    // Anything else is factorized, which reuses the symbolic analysis and the
    // pivot order where they still apply.
    if (sparseMna_->tripletsMatch()) {
      sparseMna_->updateRhs();
    } else if (!sparseMna_->factorize()) {
      return TransientStatus::ERROR_STEP_FAILED;
    }

    std::size_t m = sparseMna_->voltageSourceCount();
    if (state.branchCurrents.size() < m) {
      state.branchCurrents.resize(m);
    }

    // Solve into pre-allocated buffers
    if (!sparseMna_->solveInto(state.nodeVoltages.data(), state.branchCurrents.data())) {
      return TransientStatus::ERROR_STEP_FAILED;
    }

    sparseCacheValid_ = true;
    sparseCachedDim_ = n + m;
    sparseCachedDt_ = dt;
    sparseCachedFactor_ = companions_.conductanceFactor(dt, method_);

    // Update state
    state.time = time_ + dt;
    prevVoltages_ = state.nodeVoltages;
    companions_.updateAll(state.nodeVoltages, dt, method_);
    time_ += dt;

    return TransientStatus::SUCCESS;
  }

  // Build MNA system.
  // Stamp conductances directly into LAPACK workspace (column-major)
  // to eliminate intermediate G_ allocation and copy overhead.
  std::optional<MnaSystem> stamped;
  const auto STAMP = [this, dt, &stamped] {
    const std::size_t LD = workspace_.maxDim;
    std::memset(workspace_.A.data(), 0, LD * LD * sizeof(double));
    stamped.emplace(netCount_, workspace_.A.data(), LD);

    // Stamp static elements (resistors, sources)
    invokeStampCallback(*stamped, time_ + dt);

    // Stamp companion models for reactive elements
    companions_.stampAll(*stamped, dt, method_);
  };
  STAMP();

  // The stamp says how many voltage sources there are. With more than the
  // workspaces have room for, they are given the room and the circuit is
  // stamped again into it. The workspaces grow at this step and not again.
  if (const std::size_t DIM = netCount_ + stamped->voltageSourceCount();
      !workspace_.canHandle(DIM)) {
    workspace_.prepare(DIM);
    factorizedWs_.prepare(DIM);
    STAMP();
  }
  MnaSystem& mna = *stamped;

  // Solve using pre-allocated workspace (avoids per-solve allocation)
  std::size_t n = mna.netCount();
  std::size_t m = mna.voltageSourceCount();

  // Ensure output arrays are sized (only resizes if needed)
  if (state.nodeVoltages.size() < n) {
    state.nodeVoltages.resize(n);
  }
  if (state.branchCurrents.size() < m) {
    state.branchCurrents.resize(m);
  }

  bool ok = mna.solveInto(workspace_, state.nodeVoltages.data(), state.branchCurrents.data());

  if (!ok) {
    return TransientStatus::ERROR_STEP_FAILED;
  }

  // Update state
  state.time = time_ + dt;

  // Track previous voltages for stateful stamp callbacks
  prevVoltages_ = state.nodeVoltages;

  // The factor the conductances just solved were stamped with, read before
  // the update moves the companions on.
  const double STAMPED_FACTOR = companions_.conductanceFactor(dt, method_);
  companions_.updateAll(state.nodeVoltages, dt, method_);

  time_ += dt;

  // captureLU copies the LU factors that dgesv already computed in
  // workspace_.A, so the next step needs no factorization of its own.
  if (useCachedLU_) {
    std::size_t dim = n + m;
    captureLU(dt, dim);
    cachedFactor_ = STAMPED_FACTOR;
  }

  return TransientStatus::SUCCESS;
}

/* ----------------------------- Cached LU Methods ----------------------------- */

/* ----------------------------- Capture LU from Workspace ----------------------------- */

inline void TransientSolver::captureLU(double dt, std::size_t dim) {
  const std::size_t LD = workspace_.maxDim;

  // Copy LU factors from workspace (stride LD) to factorized workspace (stride dim).
  // After dgesv, workspace_.A contains the LU decomposition in column-major format.
  // The factorized workspace uses stride = dim, so we copy column by column.
  for (std::size_t c = 0; c < dim; ++c) {
    std::memcpy(factorizedWs_.LU.data() + c * dim, workspace_.A.data() + c * LD,
                dim * sizeof(double));
  }
  std::memcpy(factorizedWs_.ipiv.data(), workspace_.ipiv.data(), dim * sizeof(int));

  factorizedWs_.dim = dim;
  factorizedWs_.factorized = true;
  cachedDt_ = dt;
}

inline TransientStatus TransientSolver::solveCachedStep(double dt, TransientState& state) {
  // Sparse matvec iterative refinement using cached LU factorization.
  //
  // Instead of building the full dense augmented matrix A_new and using dgemv,
  // we compute A_new * x_prev directly through the stamp callbacks. Each
  // stampConductance(a,b,g) accumulates g*(x[a]-x[b]) into the result vector.
  // This replaces O(n^2) memset + matrix build + dgemv with O(nnz) sparse ops.
  //
  // 1. Assemble x_prev = [nodeVoltages | branchCurrents]
  // 2. Stamp in matvec mode: conductances compute A*x contributions
  // 3. Augment: voltage source and ground constraint rows of A*x
  // 4. Compute residual r = b - A*x (element-wise)
  // 5. Solve cached_LU * dx = r  (O(n^2) back-substitution)
  // 6. Update x_new = x_prev + dx

  std::size_t n = netCount_;
  std::size_t dim = factorizedWs_.dim;
  std::size_t m = dim - n;

  // Safety: ensure state vectors are large enough for x_prev assembly
  if (state.nodeVoltages.size() < n || state.branchCurrents.size() < m) {
    return solveStep(dt, state);
  }

  // 1. Assemble x_prev = [nodeVoltages | branchCurrents]
  double* __restrict__ x = workspace_.b.data();
  std::memcpy(x, state.nodeVoltages.data(), n * sizeof(double));
  std::memcpy(x + n, state.branchCurrents.data(), m * sizeof(double));

  // 2. Zero Ax accumulator (dim doubles ~ 1.2KB vs 180KB dense matrix)
  double* __restrict__ ax = workspace_.A.data();
  std::memset(ax, 0, dim * sizeof(double));

  // 3. Stamp in matvec mode: conductances compute g*(x[a]-x[b]) directly
  MnaSystem mna(netCount_, x, ax);
  invokeStampCallback(mna, time_ + dt);
  companions_.stampAll(mna, dt, method_);

  // Dimension mismatch with cached LU: fall back to full solve
  if (n + mna.voltageSourceCount() != dim) {
    return solveStep(dt, state);
  }

  // 4. Augment Ax with voltage source and ground constraint contributions
  const auto& VSRC = mna.voltageSources();
  for (std::size_t k = 0; k < m; ++k) {
    const auto& VS = VSRC[k];
    // Column n+k has +1 at VS.pos, -1 at VS.neg
    ax[VS.pos] += x[n + k];
    ax[VS.neg] -= x[n + k];
    // Row n+k: KVL constraint V_pos - V_neg
    ax[n + k] = x[VS.pos] - x[VS.neg];
  }
  // Ground constraint: row 0 is [1 0 0...0], so Ax[0] = x[0]
  if (COMPAT_LIKELY(n > 0)) {
    ax[0] = x[0];
  }

  // 5. Build residual r = b - Ax directly into factorizedWs_.b
  double* __restrict__ r = factorizedWs_.b.data();
  const double* __restrict__ I_DATA = mna.currentVector().data();
  for (std::size_t i = 0; i < n; ++i) {
    r[i] = I_DATA[i] - ax[i];
  }
  for (std::size_t k = 0; k < m; ++k) {
    r[n + k] = VSRC[k].v - ax[n + k];
  }
  // Ground: b[0]=0, so r[0] = 0 - Ax[0]
  if (COMPAT_LIKELY(n > 0)) {
    r[0] = -ax[0];
  }

  // 6. Solve cached LU * dx = residual (O(n^2) back-substitution)
  char trans = 'N';
  lapack_int ldim = static_cast<lapack_int>(dim);
  lapack_int nrhs = 1;
  lapack_int info = 0;
  LAPACK_dgetrs(&trans, &ldim, &nrhs, factorizedWs_.LU.data(), &ldim, factorizedWs_.ipiv.data(), r,
                &ldim, &info);

  if (COMPAT_UNLIKELY(info != 0)) {
    return solveStep(dt, state);
  }

  // 7. Update solution: x_new = x_prev + dx
  for (std::size_t i = 0; i < n; ++i) {
    state.nodeVoltages[i] += r[i];
  }
  for (std::size_t i = 0; i < m; ++i) {
    state.branchCurrents[i] += r[n + i];
  }

  // 8. Update state
  state.time = time_ + dt;
  prevVoltages_ = state.nodeVoltages;
  companions_.updateAll(state.nodeVoltages, dt, method_);
  time_ += dt;

  return TransientStatus::SUCCESS;
}

/* ----------------------------- Cached Sparse LU ----------------------------- */

inline TransientStatus TransientSolver::solveCachedStepSparse(double dt, TransientState& state) {
  // Sparse iterative refinement using cached SparseLU factorization.
  //
  // Instead of rebuilding the CSC matrix and re-factorizing each sub-step,
  // we compute A_new * x_prev directly from triplets (O(nnz)), then solve
  // the residual with the cached SparseLU factors. This replaces the expensive
  // buildAugmentedMatrix + refactorize with a triplet matvec + back-solve.
  //
  // Cost per cached step: ~0.4ms (stamp + triplet matvec + back-solve)
  // vs full sparse step: ~5ms (stamp + build CSC + refactorize + solve)

  std::size_t n = netCount_;

  // Safety: ensure state vectors and sparse solver exist
  if (!sparseMna_ || state.nodeVoltages.size() < n) {
    return solveStep(dt, state);
  }

  // Clear stamps but preserve cached LU factorization
  sparseMna_->clearStamps();

  if (statefulStampCallbackSparse_) {
    statefulStampCallbackSparse_(*sparseMna_, time_ + dt, prevVoltages_);
  }

  companions_.stampAll(*sparseMna_, dt, method_);

  // Dimension check against cached factorization
  std::size_t m = sparseMna_->voltageSourceCount();
  std::size_t dim = n + m;
  if (dim != sparseCachedDim_ || state.branchCurrents.size() < m) {
    sparseCacheValid_ = false;
    return solveStep(dt, state);
  }

  // 1. Assemble x_prev = [nodeVoltages | branchCurrents]
  std::vector<double>& xBuf = workspace_.b;
  if (xBuf.size() < dim) {
    xBuf.resize(dim);
  }
  std::memcpy(xBuf.data(), state.nodeVoltages.data(), n * sizeof(double));
  std::memcpy(xBuf.data() + n, state.branchCurrents.data(), m * sizeof(double));

  // 2. Compute A*x_prev via triplet matvec (O(nnz), no CSC build)
  std::vector<double>& axBuf = workspace_.A;
  if (axBuf.size() < dim) {
    axBuf.resize(dim);
  }
  sparseMna_->computeMatvec(xBuf.data(), axBuf.data(), dim);

  // 3. Build RHS b
  const auto& I_DATA = sparseMna_->currentVector();
  const auto& VSRC = sparseMna_->voltageSources();

  // 4. Compute residual r = b - Ax
  //    Reuse workspace_.b for residual (we no longer need x_prev in it)
  //    Actually, we still need x_prev for the update step, so use a separate buffer
  std::vector<double>& rBuf = factorizedWs_.b;
  if (rBuf.size() < dim) {
    rBuf.resize(dim);
  }

  // Current injection rows
  for (std::size_t i = 0; i < n; ++i) {
    rBuf[i] = I_DATA[i] - axBuf[i];
  }
  // Voltage source rows
  for (std::size_t k = 0; k < m; ++k) {
    rBuf[n + k] = VSRC[k].v - axBuf[n + k];
  }
  // Ground constraint: b[0] = 0, so r[0] = 0 - ax[0] = -ax[0]
  if (COMPAT_LIKELY(n > 0)) {
    rBuf[0] = -axBuf[0];
  }

  // 5. Solve cached SparseLU * dx = residual
  //    Reuse axBuf as dx output (no longer needed)
  if (!sparseMna_->solveCached(rBuf.data(), axBuf.data(), dim)) {
    // Cache solve failed, fall back to full solve
    sparseCacheValid_ = false;
    return solveStep(dt, state);
  }

  // 6. Update solution: x_new = x_prev + dx
  for (std::size_t i = 0; i < n; ++i) {
    state.nodeVoltages[i] += axBuf[i];
  }
  for (std::size_t i = 0; i < m; ++i) {
    state.branchCurrents[i] += axBuf[n + i];
  }

  // 7. Update state
  state.time = time_ + dt;
  prevVoltages_ = state.nodeVoltages;
  companions_.updateAll(state.nodeVoltages, dt, method_);
  time_ += dt;

  return TransientStatus::SUCCESS;
}

/* ----------------------------- Dual-LU Caching ----------------------------- */

inline TransientStatus TransientSolver::stepDual(double dt, int stateIdx, TransientState& state) {
  // Validate state index
  if (stateIdx < 0 || stateIdx > 1) {
    return TransientStatus::ERROR_STEP_FAILED;
  }

  // Check if we have a valid cache for this state
  const double FACTOR = companions_.conductanceFactor(dt, method_);
  if (dualFactorizedWs_[stateIdx].isFactorized() &&
      std::fabs(dt - dualCachedDt_[stateIdx]) < 1e-15 * dt &&
      FACTOR == dualCachedFactor_[stateIdx]) {
    return solveDualCachedStep(dt, stateIdx, state);
  }

  // Need to build and factorize for this state
  if (!buildAndFactorizeDual(dt, stateIdx)) {
    // Fall back to regular solve
    return solveStep(dt, state);
  }

  dualCachedDt_[stateIdx] = dt;
  dualCachedFactor_[stateIdx] = FACTOR;
  return solveDualCachedStep(dt, stateIdx, state);
}

inline bool TransientSolver::buildAndFactorizeDual(double dt, int stateIdx) {
  // Create or reuse cached MNA system for this state
  if (!dualCachedMna_[stateIdx]) {
    dualCachedMna_[stateIdx] = std::make_unique<MnaSystem>(netCount_);
  }

  dualCachedMna_[stateIdx]->clear();

  // Stamp static elements
  invokeStampCallback(*dualCachedMna_[stateIdx], time_ + dt);

  // Stamp companion conductances
  companions_.stampConductanceAll(*dualCachedMna_[stateIdx], dt, method_);

  // Room for the factors of what was stamped, and at least for SOURCE_ROOM
  // voltage sources. prepare() only ever grows.
  dualFactorizedWs_[stateIdx].prepare(
      netCount_ + std::max(SOURCE_ROOM, dualCachedMna_[stateIdx]->voltageSourceCount()));

  // Factorize
  bool ok = dualCachedMna_[stateIdx]->factorize(dualFactorizedWs_[stateIdx]);

  return ok;
}

inline TransientStatus TransientSolver::solveDualCachedStep(double dt, int stateIdx,
                                                            TransientState& state) {
  auto& mna = *dualCachedMna_[stateIdx];
  auto& ws = dualFactorizedWs_[stateIdx];

  // Clear and re-stamp (matrix structure unchanged)
  mna.clear();

  invokeStampCallback(mna, time_ + dt);

  companions_.stampAll(mna, dt, method_);

  // Factors of another dimension are another circuit's: a voltage source
  // was added or removed since they were built. They are dropped and the
  // step is taken through a factorization of what is stamped now.
  if (netCount_ + mna.voltageSourceCount() != ws.dim) {
    ws.invalidate();
    return stepDual(dt, stateIdx, state);
  }

  // Ensure output arrays are sized
  if (state.nodeVoltages.size() < netCount_) {
    state.nodeVoltages.resize(netCount_);
  }
  if (state.branchCurrents.size() < mna.voltageSourceCount()) {
    state.branchCurrents.resize(mna.voltageSourceCount());
  }

  // Solve using cached LU (O(n^2) back-substitution)
  bool ok = mna.solveFactorized(ws, state.nodeVoltages.data(), state.branchCurrents.data());

  if (!ok) {
    return solveStep(dt, state);
  }

  state.time = time_ + dt;

  // Track previous voltages for stateful stamp callbacks
  prevVoltages_ = state.nodeVoltages;

  companions_.updateAll(state.nodeVoltages, dt, method_);
  time_ += dt;

  return TransientStatus::SUCCESS;
}

/* ----------------------------- Run Simulation ----------------------------- */

inline TransientResult TransientSolver::run(const TransientConfig& config, bool recordHistory) {
  TransientResult result;

  // A span with no countable number of steps is no run: a step or a span
  // that is not above zero, not a number, or too many steps to count.
  const TransientConfig::StepPlan PLAN = config.stepPlan();
  const std::size_t WHOLE_STEPS = PLAN.whole;
  const double LAST_STEP = PLAN.last;
  const std::size_t STEPS = WHOLE_STEPS + (LAST_STEP > 0.0 ? 1U : 0U);
  if (STEPS == 0) {
    result.success = false;
    result.errorMessage = "Invalid time configuration";
    return result;
  }

  // Set integration method from configuration
  method_ = config.method;

  // Reset time (but NOT companions - they hold initial conditions)
  time_ = config.tStart;

  // Initialize state
  TransientState state;
  state.resize(netCount_, 0);

  // Compute DC operating point if requested
  if (config.dcOpPoint) {
    TransientStatus dcStatus = computeDC(state);
    if (dcStatus != TransientStatus::SUCCESS) {
      result.success = false;
      result.errorMessage = "DC operating point solve failed";
      return result;
    }
  } else {
    // Initialize with zeros
    state.time = config.tStart;
    std::fill(state.nodeVoltages.begin(), state.nodeVoltages.end(), 0.0);
    std::fill(state.branchCurrents.begin(), state.branchCurrents.end(), 0.0);
  }

  // The run reports the Newton work of its own steps, not the solver's totals.
  const std::size_t ITERATIONS_BEFORE = newtonIterationCount_;
  const std::size_t UNCONVERGED_BEFORE = unconvergedStepCount_;
  const auto COUNT_NEWTON = [this, &result, ITERATIONS_BEFORE, UNCONVERGED_BEFORE] {
    result.nonlinearIters = newtonIterationCount_ - ITERATIONS_BEFORE;
    result.unconvergedSteps = unconvergedStepCount_ - UNCONVERGED_BEFORE;
  };

  // Reserve history if recording
  if (recordHistory) {
    result.history.reserve(STEPS + 1);
    result.history.push_back(state); // Initial state
  }

  // The steps are counted, and each ends at a time worked out from its
  // number: summing step lengths lands beside the end time, and a loop that
  // ran until the sum reached it would take one more step of the difference.
  for (std::size_t k = 1; k <= STEPS; ++k) {
    const double dt = (k <= WHOLE_STEPS) ? config.tStep : LAST_STEP;

    TransientStatus stepStatus = step(dt, state);

    if (stepStatus != TransientStatus::SUCCESS) {
      result.success = false;
      result.errorMessage = (stepStatus == TransientStatus::ERROR_CONVERGENCE
                                 ? "Newton iteration did not converge at t="
                                 : "Time step failed at t=") +
                            std::to_string(time_);
      result.finalTime = time_;
      result.finalState = state;
      COUNT_NEWTON();
      return result;
    }

    time_ = (k == STEPS) ? config.tEnd : config.tStart + static_cast<double>(k) * config.tStep;
    state.time = time_;
    result.stepsTaken++;

    if (recordHistory) {
      result.history.push_back(state);
    }
  }

  COUNT_NEWTON();
  result.success = true;
  result.finalTime = time_;
  result.finalState = std::move(state);

  return result;
}

} // namespace sim::electronics::algorithms::transient

#endif // APEX_TRANSIENTSOLVER_TPP
