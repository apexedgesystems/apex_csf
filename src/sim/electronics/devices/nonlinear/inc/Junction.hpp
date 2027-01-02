#ifndef APEX_JUNCTION_HPP
#define APEX_JUNCTION_HPP
/**
 * @file Junction.hpp
 * @brief Numerical helpers shared by the p-n junction models (diodes, BJT
 *        junctions, JFET gate).
 *
 * A junction current grows as exp(V / (n*Vt)). Newton-Raphson on a circuit
 * with a junction starts from a linearization with almost no conductance, so
 * its first step puts most of the supply across the junction. From there the
 * linearization is so steep that each further step lowers the junction
 * voltage by only about n*Vt, and a solve needs (V_supply / n*Vt) iterations
 * to come back down. Limiting the junction-voltage step between iterations
 * removes that: the iterate climbs the exponential in steps the model can
 * follow and converges in a handful of iterations.
 *
 * The exponential itself overflows a double above an argument of about 709,
 * which a Newton iterate can reach before the limiter above has a previous
 * voltage to work from. Every junction model therefore evaluates its
 * exponential through limitedExp(): the true exponential up to EXP_LINEAR_FROM
 * and its tangent line beyond. Value and slope are consistent with each
 * other, and with positive finite parameters both stay finite at the
 * junction voltages a solve passes through: tens and hundreds of volts
 * either way (the unit tests check +/-20 V and +/-100 V). This is not a
 * guarantee for every finite input. The tangent itself overflows for an
 * argument near 3e273, and no function here checks that a saturation current
 * or a thermal voltage is positive, with the one exception of
 * seriesJunctionVoltage().
 *
 * Beyond the tangent point the value is the continuation and not the
 * junction's: at the default thermal voltage that is 2.08 V across a bare
 * junction, where the exponential would give a 1e-14 A junction 5e20 A.
 *
 * RT-safety: every function is static, allocates nothing and does a bounded
 * amount of work. seriesJunctionVoltage() and withSeriesResistance() iterate,
 * up to SERIES_MAX_ITER times, and how many depends on their inputs.
 * Thread-safety: Safe (stateless, pure functions).
 */

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>

namespace sim::electronics::devices::nonlinear {

/* ----------------------------- JunctionPoint ----------------------------- */

/// Current through a junction and its derivative with respect to the terminal voltage.
struct JunctionPoint {
  double current = 0.0;     ///< Current (A), positive forward.
  double conductance = 0.0; ///< dI/dV (S).
};

/* ----------------------------- JunctionDepletion ----------------------------- */

/**
 * @brief The shape of a graded junction's depletion charge: what
 *        Junction::depletion() reads besides the voltage.
 *
 * With CJ the zero-bias capacitance, the capacitance is
 * `CJ (1 - v / potential)^-grading` below `straightFrom` and continues from
 * there along a straight line.
 */
struct JunctionDepletion {
  double potential = 0.0;    ///< Junction potential (V).
  double grading = 0.0;      ///< Grading coefficient, below 1.
  double straightFrom = 0.0; ///< FC times the potential: the capacitance is straight above (V).
  double f1 = 0.0;           ///< Depletion charge at straightFrom, per farad of CJ (V).
  double f2 = 0.0;           ///< (1 - FC)^(1 + grading).
  double f3 = 0.0;           ///< 1 - FC (1 + grading).
};

/// A depletion charge and its capacitance, both per farad of zero-bias capacitance.
struct JunctionStored {
  double volts = 0.0; ///< Charge per farad of CJ (V).
  double ratio = 0.0; ///< Capacitance as a multiple of CJ.
};

/* ----------------------------- Junction ----------------------------- */

/**
 * @brief Junction-voltage helpers for Newton-Raphson iteration.
 *
 * Usage:
 * @code
 * const double N_VT = params.n * params.Vt;
 * const double V_CRIT = Junction::criticalVoltage(params.Is, N_VT);
 *
 * double vOld = 0.0;
 * for (...) {
 *   const double V_SOLVED = solveLinearizedAt(vOld);
 *   vOld = Junction::limitVoltage(V_SOLVED, vOld, N_VT, V_CRIT);
 * }
 * @endcode
 */
struct Junction {
  /// Exponent above which limitedExp() continues along its tangent line.
  static constexpr double EXP_LINEAR_FROM = 80.0;

  /**
   * @brief Exponential that grows linearly above EXP_LINEAR_FROM.
   *
   * exp(x) for x <= EXP_LINEAR_FROM; exp(EXP_LINEAR_FROM) * (1 + x - EXP_LINEAR_FROM)
   * above. Continuous with a continuous first derivative.
   *
   * @param x Exponent (junction voltage over n*Vt).
   * @return Limited exponential.
   * @note RT-safe.
   */
  [[nodiscard]] static double limitedExp(double x) noexcept {
    if (x <= EXP_LINEAR_FROM) {
      return std::exp(x);
    }
    return std::exp(EXP_LINEAR_FROM) * (1.0 + x - EXP_LINEAR_FROM);
  }

  /**
   * @brief Derivative of limitedExp() with respect to its argument.
   * @param x Exponent (junction voltage over n*Vt).
   * @return exp(x) up to EXP_LINEAR_FROM, exp(EXP_LINEAR_FROM) above.
   * @note RT-safe.
   */
  [[nodiscard]] static double limitedExpSlope(double x) noexcept {
    return std::exp(std::min(x, EXP_LINEAR_FROM));
  }

  /**
   * @brief Ideal junction current Is * (exp(V / (n*Vt)) - 1), exponential limited.
   * @param v Junction voltage (V), positive forward.
   * @param is Saturation current (A).
   * @param nVt Ideality factor times thermal voltage (V).
   * @return Junction current (A).
   * @note RT-safe.
   */
  [[nodiscard]] static double current(double v, double is, double nVt) noexcept {
    return is * (limitedExp(v / nVt) - 1.0);
  }

  /**
   * @brief Derivative of current() with respect to the junction voltage.
   * @param v Junction voltage (V), positive forward.
   * @param is Saturation current (A).
   * @param nVt Ideality factor times thermal voltage (V).
   * @return Junction conductance (S).
   * @note RT-safe.
   */
  [[nodiscard]] static double conductance(double v, double is, double nVt) noexcept {
    return (is / nVt) * limitedExpSlope(v / nVt);
  }

  /// Iteration limit of seriesJunctionVoltage().
  static constexpr int SERIES_MAX_ITER = 60;

  /// A junction voltage found by seriesJunctionVoltage(), and how.
  struct SeriesSolve {
    double junctionVolts = 0.0; ///< Voltage across the junction itself (V).
    int iterations = 0;         ///< Evaluations of the terminal equation.
    bool converged = false;     ///< Whether the solve met its tolerance.
  };

  /**
   * @brief Junction voltage of a junction behind a series resistance.
   *
   * The terminal voltage divides between the junction and the resistance:
   *   V = Vj + Rs * Is * (exp(Vj / (n*Vt)) - 1)
   * The left-hand side minus V is increasing and convex in Vj, and its root
   * lies between 0 and V: the junction takes part of the terminal voltage,
   * in the terminal voltage's sense. Newton's method from a start at or
   * above the root descends onto it without overshoot; from below, its
   * first step can land far up the exponential, from where each further
   * step comes down by only about n*Vt. The start is therefore always an
   * upper one:
   *   - forward, the smaller of V (all of it across the junction) and the
   *     junction voltage that would pass V / Rs (all of it across the
   *     resistance);
   *   - reverse, 0 V.
   *
   * The solve has converged when the terminal equation is met to within
   * 1e-15 of the sizes of its three terms, which is what a double resolves
   * of their sum, or when a step is below 1e-15 of |Vj| + n*Vt, which is
   * what it resolves of Vj. It stops there, or at SERIES_MAX_ITER
   * evaluations, and says which.
   *
   * The argument above is about real numbers. In doubles it holds over
   * the values diodes have, where every solve converges (checked from
   * -100 V to 100 V, saturation currents from 1e-16 A to 1 mA, n*Vt from
   * 15 mV to 52 mV and resistances from 1 uohm to 1 Tohm). Two kinds of
   * input are outside it:
   *   - A saturation current or thermal voltage that is not positive, and a
   *     voltage, saturation current, thermal voltage or resistance that is
   *     not finite. These are refused before any evaluation and are not
   *     reported as converged.
   *   - Finite values so large or small that the arithmetic overflows or
   *     underflows (hundreds of orders of magnitude from a diode's). These
   *     are not refused. The solve may run to the limit, which is not
   *     reported as converged, or stop at a point that is not a solution,
   *     which is.
   *
   * @param v Terminal voltage (V), positive forward. Finite.
   * @param is Saturation current (A). Positive and finite.
   * @param nVt Ideality factor times thermal voltage (V). Positive and finite.
   * @param rs Series resistance (ohm). Positive and finite.
   * @return The junction voltage, the evaluations taken and whether they converged.
   * @note RT-safe: at most SERIES_MAX_ITER iterations, no allocation.
   */
  [[nodiscard]] static SeriesSolve seriesJunctionVoltage(double v, double is, double nVt,
                                                         double rs) noexcept {
    const bool FINITE =
        std::isfinite(v) && std::isfinite(is) && std::isfinite(nVt) && std::isfinite(rs);
    if (!(FINITE && is > 0.0 && nVt > 0.0)) {
      return {0.0, 0, false};
    }
    double vj = v > 0.0 ? std::min(v, nVt * std::log1p(v / (rs * is))) : 0.0;
    for (int iter = 1; iter <= SERIES_MAX_ITER; ++iter) {
      const double DROP = rs * current(vj, is, nVt);
      const double RESIDUAL = vj + DROP - v;
      if (std::abs(RESIDUAL) <= 1e-15 * (std::abs(vj) + std::abs(DROP) + std::abs(v))) {
        return {vj, iter, true};
      }
      const double STEP = RESIDUAL / (1.0 + rs * conductance(vj, is, nVt));
      vj -= STEP;
      if (std::abs(STEP) <= 1e-15 * (std::abs(vj) + nVt)) {
        return {vj, iter, true};
      }
    }
    return {vj, SERIES_MAX_ITER, false};
  }

  /**
   * @brief Current and conductance of a junction behind a series resistance.
   *
   * The junction voltage is found by seriesJunctionVoltage(); the current
   * is the junction's at that voltage, and the conductance follows from
   * differentiating the terminal equation.
   *
   * A solve that did not converge returns no number: both values are NaN.
   * Over the values diodes have every solve converges; what
   * seriesJunctionVoltage() refuses does not, and what it says of values
   * far outside a diode's holds here. With a series resistance of zero or
   * less there is no solve and nothing is refused: the junction's own
   * current and conductance are returned for whatever was passed.
   *
   * A NaN is for the caller to notice. Stamped into an MNA system it is
   * not reported by the system's solve, which can succeed with a node
   * voltage that is NaN.
   *
   * @param v Terminal voltage (V), positive forward.
   * @param is Saturation current (A), positive.
   * @param nVt Ideality factor times thermal voltage (V), positive.
   * @param rs Series resistance (ohm); zero or negative means none.
   * @return Current, and dI/dV = gj / (1 + gj * Rs) at the solved point; NaN
   *         for both if the solve did not converge.
   * @note RT-safe: at most SERIES_MAX_ITER iterations, no allocation.
   */
  [[nodiscard]] static JunctionPoint withSeriesResistance(double v, double is, double nVt,
                                                          double rs) noexcept {
    if (rs <= 0.0) {
      return {current(v, is, nVt), conductance(v, is, nVt)};
    }
    const SeriesSolve SOLVED = seriesJunctionVoltage(v, is, nVt, rs);
    if (!SOLVED.converged) {
      const double NONE = std::numeric_limits<double>::quiet_NaN();
      return {NONE, NONE};
    }
    const double GJ = conductance(SOLVED.junctionVolts, is, nVt);
    return {current(SOLVED.junctionVolts, is, nVt), GJ / (1.0 + GJ * rs)};
  }

  /**
   * @brief Voltage above which a junction's step is limited.
   *
   * The point of maximum curvature of the junction I-V curve:
   *   Vcrit = n*Vt * ln(n*Vt / (sqrt(2) * Is))
   *
   * @param is Junction saturation current (A).
   * @param nVt Ideality factor times thermal voltage (V).
   * @return Critical voltage (V).
   * @note RT-safe.
   */
  [[nodiscard]] static double criticalVoltage(double is, double nVt) noexcept {
    return nVt * std::log(nVt / (std::sqrt(2.0) * is));
  }

  /**
   * @brief Limit the change of a junction voltage between two iterations.
   *
   * A proposed voltage is accepted when it is below the critical voltage or
   * within two thermal voltages of the previous one. Otherwise the step is
   * taken in current instead of voltage: the new voltage is the one whose
   * exponential current matches the linear extrapolation of the old
   * operating point, which grows only logarithmically with the proposed
   * step.
   *
   * Two cases have no such voltage. Where the extrapolated current is not
   * positive, which here is a step down of more than two thermal voltages
   * that still ends above the critical voltage, the result is the critical
   * voltage, and so lies below the proposal. Where the previous voltage
   * is not positive there is no operating point on the exponential to
   * extrapolate from, and the result is nVt * ln(vNew / nVt).
   *
   * A proposal at or below the critical voltage is returned as it is,
   * however far it lies from the previous voltage: a step toward reverse
   * bias is not limited.
   *
   * @param vNew Junction voltage proposed by the linear solve (V).
   * @param vOld Junction voltage of the previous iteration (V).
   * @param nVt Ideality factor times thermal voltage (V).
   * @param vCrit Critical voltage from criticalVoltage() (V).
   * @return The junction voltage to linearize at next (V).
   * @note RT-safe.
   */
  [[nodiscard]] static double limitVoltage(double vNew, double vOld, double nVt,
                                           double vCrit) noexcept {
    if (vNew <= vCrit || std::abs(vNew - vOld) <= 2.0 * nVt) {
      return vNew;
    }
    if (vOld > 0.0) {
      const double ARG = 1.0 + (vNew - vOld) / nVt;
      return (ARG > 0.0) ? vOld + nVt * std::log(ARG) : vCrit;
    }
    return nVt * std::log(vNew / nVt);
  }

  /// An exponential and its slope.
  struct Exponential {
    double value = 0.0;
    double slope = 0.0;
  };

  /**
   * @brief limitedExp() and limitedExpSlope() of one argument from one call of exp.
   * @param x Exponent (junction voltage over n*Vt).
   * @note RT-safe.
   */
  [[nodiscard]] static Exponential exponential(double x) noexcept {
    const double SLOPE = std::exp(std::min(x, EXP_LINEAR_FROM));
    return {x <= EXP_LINEAR_FROM ? SLOPE : SLOPE * (1.0 + x - EXP_LINEAR_FROM), SLOPE};
  }

  /**
   * @brief Limit a junction's step between two iterations as SPICE limits it.
   *
   * A step that ends above the critical voltage and is longer than two
   * thermal voltages is taken in current: from a forward voltage, up by
   * `vt (2 + ln(step / vt - 2))` or down by `vt (2 + ln(2 - step / vt))`;
   * from a voltage that is not forward, to `vt ln(vNew / vt)`. Any other
   * step that ends in reverse goes no further than to twice the previous
   * voltage less a volt, or to a volt below the previous voltage's negative
   * from a forward one.
   *
   * @param vNew Junction voltage proposed by the linear solve (V).
   * @param vOld Junction voltage the junction was last evaluated at (V).
   * @param vt Thermal voltage of the limiting, times the emission coefficient
   *        where the device limits with it (V).
   * @param vCritical Voltage above which a step is limited (V).
   * @param limited Set where the result is not @p vNew; left alone otherwise.
   * @return The voltage to evaluate at: @p vNew itself, bit for bit, when
   *         the step is not limited.
   * @note RT-safe.
   */
  [[nodiscard]] static double limitStep(double vNew, double vOld, double vt, double vCritical,
                                        bool& limited) noexcept {
    if (vNew > vCritical && std::abs(vNew - vOld) > vt + vt) {
      limited = true;
      if (vOld > 0.0) {
        const double ARG = (vNew - vOld) / vt;
        return ARG > 0.0 ? vOld + vt * (2.0 + std::log(ARG - 2.0))
                         : vOld - vt * (2.0 + std::log(2.0 - ARG));
      }
      return vt * std::log(vNew / vt);
    }
    if (vNew < 0.0) {
      const double FLOOR = vOld > 0.0 ? -vOld - 1.0 : 2.0 * vOld - 1.0;
      if (vNew < FLOOR) {
        limited = true;
        return FLOOR;
      }
    }
    return vNew;
  }

  /**
   * @brief A graded junction's depletion charge and capacitance at a voltage.
   *
   * Below `straightFrom` the charge is that of the capacitance
   * `(1 - v / potential)^-grading`; above, of the straight line that
   * continues it with the same value and slope.
   *
   * @param v Junction voltage (V), positive forward.
   * @param shape The junction's shape.
   * @return Charge and capacitance per farad of zero-bias capacitance.
   * @note RT-safe.
   */
  [[nodiscard]] static JunctionStored depletion(double v, const JunctionDepletion& shape) noexcept {
    if (v < shape.straightFrom) {
      const double ARG = 1.0 - v / shape.potential;
      const double SARG = std::exp(-shape.grading * std::log(ARG));
      return {shape.potential * (1.0 - ARG * SARG) / (1.0 - shape.grading), SARG};
    }
    return {shape.f1 + (shape.f3 * (v - shape.straightFrom) +
                        (shape.grading / (shape.potential + shape.potential)) *
                            (v * v - shape.straightFrom * shape.straightFrom)) /
                           shape.f2,
            (shape.f3 + shape.grading * v / shape.potential) / shape.f2};
  }

  /// A junction's current and its slope by the junction's voltage.
  struct Branch {
    double current = 0.0;     ///< (A).
    double conductance = 0.0; ///< (S).
  };

  /**
   * @brief One junction's current as SPICE's transistors have it.
   *
   * `saturation (exp(v / nVt) - 1)` down to `-3 nVt`, and below it
   * `-saturation (1 + (3 nVt / (e v))^3)`: a current that keeps a slope far
   * into reverse and tends to the saturation current's negative. The
   * exponential is continued along its tangent above an exponent of 80
   * (exponential()).
   *
   * @param v Junction voltage (V), positive forward.
   * @param saturation Saturation current (A).
   * @param nVt Emission coefficient times the thermal voltage (V).
   * @note RT-safe.
   */
  [[nodiscard]] static Branch branch(double v, double saturation, double nVt) noexcept {
    if (v >= -3.0 * nVt) {
      const Exponential E = exponential(v / nVt);
      return {saturation * (E.value - 1.0), saturation * E.slope / nVt};
    }
    double arg = 3.0 * nVt / (v * std::numbers::e);
    arg = arg * arg * arg;
    return {-saturation * (1.0 + arg), saturation * 3.0 * arg / v};
  }
};

} // namespace sim::electronics::devices::nonlinear

#endif // APEX_JUNCTION_HPP
