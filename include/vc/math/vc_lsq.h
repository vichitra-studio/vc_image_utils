// Copyright (c) 2026 Shantanu Agarwal
// SPDX-License-Identifier: AGPL-3.0-only

#pragma once

#include <span>

#include "vc/core/vc_scalar.h" // vc::float32 -- leaf header

namespace vc::math {

// S5 -- A LEAST-SQUARES LINE FIT, BY THE NORMAL EQUATIONS.
//
// ---- WHY A LINE AND NOT AN AFFINE FIT ---------------------------------------
//
// Section I.5(a), resolved 2026-11-25. The lesson -- normal equations, the
// Gaussian-likelihood reading, the gradient-descent cross-check -- is the
// same at two parameters and at six. What six adds is a 6x6 solve, which this
// tree has no tool for and P3 does not teach; the affine fit belongs to P11b.
// The caller that matters here is about eleven weeks out: the sensor noise
// model, a slope and a floor, two parameters. One sentence carries what the
// affine version would have taught: the normal equations do not care how many
// parameters there are; what changes is the solver you need to apply them.
//
// ---- THE METHOD IS ALREADY WRITTEN DOWN, AND ITS CORE IS THE LEARNER'S ----
//
// notes/optimization.txt section 16. The normal equations (16.4) and the
// closed form (16.5) are the learner's, derived by hand in X5. The readings
// around them -- the misses balancing (16.6), the trough (16.7) and the case
// for centring (16.8) -- were partly supplied, and 16.9 says which part. This
// header does not restate any of it. Turning that page into code is the
// slice.
//
// ---- THE CONTRACT -----------------------------------------------------------
//
//   - It minimises E(m, c) = sum over i of (m*x_i + c - y_i)^2. VERTICAL
//     misses: all of the error is assumed to be in y (section 16.2).
//
//   - It returns the slope and the intercept in the ORIGINAL units of x. If
//     you centre inside -- section 16.8's method -- the intercept you compute
//     is the line's height at the centre of the data, and it has to be
//     converted back before it is returned. Section 15 already records that
//     exact slip once (the centred c, mean(y), "is the intercept").
//
//   - On noise-free data generated from a chosen line, it returns that line,
//     to a few float32 roundings, on a handful of points like the suite's.
//     That includes x-values near 10000, where
//     n*sum(x^2) and sum(x)^2 are both about 900 million and float32 holds
//     only multiples of 64. There the uncentred determinant -- truly 6 --
//     comes out NEGATIVE, never 6: -32, -41 or -64 in the measurements so
//     far, depending on how the expression is written and on what the
//     compiler fuses (section 16.8, REASON 2). A negative D is worse than a
//     zero one. Zero at least looks broken; a negative D looks like an
//     ordinary number and divides happily.
//
//   - CENTRING IN FLOAT32 IS NOT EXACT EITHER. 16.8's centred formulas are
//     exact-arithmetic statements: they rely on the centred x-values adding
//     to exactly 0. In float32 they do only when the COMPUTED mean of x is
//     exact, and often it is not: the true mean may not be a float32 number,
//     or the sum may round on the way to it. The suite has a far fixture
//     where that happens and matters.
//
//     IN FAIRNESS TO THE OTHER ROUTE: the far fixtures fail an UNCENTRED
//     formula computed in float32. The same formula accumulated in double
//     passes them, and every other gate here too: double has 29 more bits to
//     spend before the cancellation reaches the answer. It is not immune,
//     only later -- a thousand points near 943, each either on one float32
//     value or one float32 step above it, gave a double D that was negative
//     (measured). The suite does not pretend otherwise. Centring is still
//     the method 16.8 derived, and the one that does not depend on having a
//     wider type to hide in.
//
// ---- WHAT IT REJECTS: ALL vc_error_code::invalid_argument, WITH "fit_line"
//      IN THE MESSAGE
//
//   - xs and ys of different lengths
//   - fewer than two points. One point is a trough: every line through it
//     fits perfectly (section 16.7)
//   - any x or y that is not finite -- NaN or infinite, in either
//   - x-values with NO SPREAD. All equal means D = 0, and every line through
//     the stack fits equally well (section 16.7, "ALL x EQUAL").
//
//     THE NO-SPREAD TEST MUST NOT BE A FIXED THRESHOLD. Four cases pin it:
//       - seven copies of 0.7. Summed in order in float32, their mean comes
//         out one float32 step below 0.7, so every centred deviation is one
//         step, not zero. It MUST be rejected. So a test of "the computed
//         spread == 0" misses it -- and so does any cutoff that sits at or
//         below one float32 step's worth of spread.
//       - x = 1e-8, 2e-8, 3e-8: tiny, but genuinely spread -- spaced a
//         third of the largest apart. It must NOT be rejected. Its spread,
//         squared and summed, is SMALLER than the 0.7 stack's as an
//         in-order float32 mean leaves it, so for that computation no
//         fixed cutoff can reject the stack and keep this. (A mean
//         computed exactly leaves the stack at exactly 0, and a fixed
//         cutoff has a window again. So does a fixed cutoff on a different
//         quantity, such as the range. Fixtures cannot close those
//         windows: below a spread of about 1e-19 even a correct float32
//         fit degrades, as the squared spread goes subnormal. The
//         principle has to.)
//       - x = 10000, 10001, 10002, in group 3. A spread of about 1 on values
//         of about 10000 is about a thousand float32 steps wide. A relative
//         test can still reject it if it measures the spread against the
//         wrong kind of quantity (measured: group 3 then reports "THREW on
//         valid input").
//       - every x = 0. A cutoff measured against the size of the x-values
//         is then 0 itself, so the test meets 0 against 0, and the stack
//         must still be rejected (added 2026-12-11).
//     A test of "are all the x-values exactly identical" is a legitimate
//     reading of "all equal" and passes all four. WHERE A RELATIVE CUTOFF
//     SITS, between one float32 step and genuinely spread, is your call: the
//     contract pins the cases and the principle, not a number. A bowl has no
//     natural scale -- the absolute-tolerance defect section H.5.7 recorded
//     twice in one week.
//
// ---- inverse(vc_mat2): WHAT ITS CUTOFF DOES HERE ----------------------------
//
// The tree's 2x2 inverse rejects |determinant| < singular_tolerance = 1e-8.
// That is an ABSOLUTE cutoff, and vc_linalg.h says when it stops being right:
// "entries [that] span many orders of magnitude". Least squares is that
// case. On the 1e-8 fixture the table's determinant is far below 1e-8, so a
// solve through inverse() throws on valid data, centred or not. On the
// uncentred far fixture float32 turns the determinant into a negative number
// far above 1e-8 in size, so the inverse does NOT throw: in this tree's
// debug and release builds it returns slope 1, intercept -11530, for a true
// 0.5 and 3 (with fusing switched off: slope 0.5, intercept -8192 -- still
// wrong). Centring AND rescaling x before the solve moves the table's
// entries near 1 and the cutoff stops mattering -- which is the point: the
// cutoff is about units, not about whether the problem has an answer.
//
// ---- WHAT IT DOES NOT DO ----------------------------------------------------
//
//   - No weights. Every point counts the same -- one bell, one sigma, for
//     every reading (section 17.2, "identically distributed"). That is an
//     assumption a real sensor only approximately meets: shot noise widens
//     with brightness (also 17.2). Weighting is out of scope here.
//   - No rescaling of x is REQUIRED. Dividing by the spread shapes the bowl
//     for gradient descent; the closed form does not walk, so it does not
//     care. Do it if you like -- the contract is about the returned line --
//     but know that the division rounds every centred x-value, so they stop
//     adding to exactly 0 even where the mean was exact: the centring
//     paragraph above then applies on both far fixtures.
//   - No noise estimate. sigma never changes which line wins (section 17.4).
//   - No accuracy promise for many points or for extreme sizes (measured
//     2026-12-11). Running sums in float32 lose more as the count grows: on
//     65536 noise-free points spread over 0..65535, a correct centred fit
//     lands its intercept about 0.1 off a true 12.5. How the noise-model
//     caller sums is its decision (P5-slice), not this contract's. And
//     float32 cannot square every finite deviation: past about 1e19 the
//     squared spread overflows (a slope of exactly 0 came back for x near
//     1e20), and near 1e-23 it underflows to 0 and the slope comes back
//     infinite. Guarding those is allowed, not required.

struct line_fit {
    vc::float32 slope = 0.0F;     // m
    vc::float32 intercept = 0.0F; // c: the line's height at x = 0
};

[[nodiscard]] line_fit fit_line(std::span<const vc::float32> xs,
                                std::span<const vc::float32> ys);

} // namespace vc::math
