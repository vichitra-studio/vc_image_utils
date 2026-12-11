// Copyright (c) 2026 Shantanu Agarwal
// SPDX-License-Identifier: AGPL-3.0-only

// S5 -- a least-squares line fit, and its acceptance suite.
//
// The contract lives in vc/math/vc_lsq.h. This file is the part that would
// catch a wrong implementation.
//
// THREE THINGS IN HERE ARE THE LEARNER'S, and every other line is the
// suite's:
//
//   1. vc::math::fit_line, in src/math/vc_lsq.cpp -- the closed form.
//   2. lsq_gradient(), below -- X5's two partial derivatives.
//   3. cross_check_step(), below -- X4's reasoning, applied to this bowl.
//
// Until each was written it threw the "is NOT IMPLEMENTED" sentinel, and the
// groups that needed it were filed as SKIPPED -- green, with the SKIPPED
// count in the summary. The machinery stays: a body put back to a stub shows
// up as SKIPPED, never as a pass. 0 SKIPPED WAS A WEEK-11 CLOSE CONDITION.
//
// WHY THE SUITE OWNS E AND THE LEARNER OWNS ITS GRADIENT. Group 5 checks the
// learner's gradient against finite differences of E. If one hand wrote
// both, one shared mistake -- a dropped 2, say, which section 15 records the
// learner making once --
// would sit in both and the check would pass. So E is defined here, once, as
// section 16 defines it: the plain sum of squared misses, with NO 0.5 in
// front.
//
// WHERE EXPECTED VALUES COME FROM. Three sources and no others:
//
//   - THE LEARNER'S OWN HAND RESULT. Group 2 is X5: (0, 1), (1, 3), (2, 4) give
//     m = 3/2 and c = 7/6.
//   - CONSTRUCTION. Groups 3 and 4 generate y from a line chosen here, with
//     no noise, so the right answer is that line and nothing is computed and
//     believed.
//   - AN INDEPENDENT SOLVER. Group 6 asks Eigen, in double, by QR on the
//     data table itself. QR never forms the normal equations, so it shares
//     no construction with the code under test; agreeing with it means
//     more than agreeing with a second copy of the same method.
//
// THE CROSS-CHECK PROVES AGREEMENT, NOT CORRECTNESS (section I.3). Group 7
// runs S4's gradient_descent on E and requires it to land on fit_line's
// answer. Both read the same data, so a wrong data table would make both
// wrong together and that gate would stay green. Groups 2, 3 and 6 are the
// independent anchors; group 7 checks that the two solvers agree.

#include <Eigen/Dense>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <functional>
#include <iomanip>
#include <iostream>
#include <limits>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

#include "vc/core/vc_error_code.h"
#include "vc/core/vc_exception.h"
#include "vc/math/vc_linalg.h"
#include "vc/math/vc_lsq.h"
#include "vc/math/vc_optimize.h"

namespace {

using vc::math::gd_config;
using vc::math::gd_result;
using vc::math::gd_stop;
using vc::math::line_fit;
using vc::math::vc_vec2;

using values = std::vector<float>;

int g_passed = 0;
int g_skipped = 0;
int g_failed = 0;

bool check(bool condition, const std::string& what) {
    if (condition) {
        ++g_passed;
    } else {
        ++g_failed;
        std::cerr << "FAILED: " << what << '\n';
    }
    return condition;
}

void report(const std::string& what) {
    std::cout << "  . " << what << '\n';
}

bool is_unwritten(const std::exception& e) {
    return std::string(e.what()).find("is NOT IMPLEMENTED") !=
           std::string::npos;
}

// A STUB'S THROW IS NOT AN ANSWER: rethrow it so the group is filed as
// SKIPPED, rather than reporting "your validation is wrong" on every
// rejection gate at once.
bool rejects(const std::function<void()>& f) {
    try {
        f();
    } catch (const vc::vc_exception& e) {
        // The header promises both: the code, and "fit_line" in the message.
        return e.code() == vc::vc_error_code::invalid_argument &&
               std::string(e.what()).find("fit_line") != std::string::npos;
    } catch (const std::exception& e) {
        if (is_unwritten(e)) {
            throw;
        }
        return false; // a non-vc_exception throw is never a rejection
    }
    return false;
}

line_fit fit(const values& xs, const values& ys) {
    return vc::math::fit_line(std::span<const float>(xs),
                              std::span<const float>(ys));
}

constexpr float k_eps = std::numeric_limits<float>::epsilon();

// Explicit widening, so every float-to-double step is visible on the page.
double wide(float v) {
    return static_cast<double>(v);
}

// ---- E, OWNED BY THE SUITE --------------------------------------------------
//
// THE PARAMETER VECTOR IS A vc_vec2 LAID OUT AS theta = (m, c): .x IS THE
// SLOPE AND .y IS THE INTERCEPT. Nothing about the type says so, which is
// why it is written here and in both slots below -- a slope and an intercept
// swapped is a defect the gates must be able to see, not one the layout hides.
float lsq_error(const values& xs, const values& ys, const vc_vec2& theta) {
    float e = 0.0F;
    for (std::size_t i = 0; i < xs.size(); ++i) {
        const float r = (theta.x * xs[i]) + theta.y - ys[i];
        e += r * r;
    }
    return e;
}

// The same E in double, for the finite differences in group 5. A float32
// central difference on a sum of squares loses half its digits to
// cancellation; in double the difference is exact to far below what the
// gate asks for, because E is a quadratic and has no third derivative.
double lsq_error_d(const values& xs, const values& ys, double m, double c) {
    double e = 0.0;
    for (std::size_t i = 0; i < xs.size(); ++i) {
        const double r = (m * wide(xs[i])) + c - wide(ys[i]);
        e += r * r;
    }
    return e;
}

// ---- THE LEARNER'S SLOT 1: THE GRADIENT OF E --------------------------------
//
// theta is the line to evaluate at -- a point on the (m, c) map, ANY line,
// not the best one: theta.x is the slope m, theta.y the intercept c. (vc_vec2
// is S4's position type, so its .x is a slope here, not a data x-value.)
// Use xs as given; do not centre inside.
//
// Return dE/dm in .x and dE/dc in .y, for E exactly as lsq_error() above
// defines it -- the plain sum, no 0.5. These are X5's two partials, section
// 16.4, before anything is set to zero.
//
// It is checked against finite differences of E (group 5), at the closed
// form's answer where it must vanish (group 5), and then it drives S4's
// optimizer (group 7).
vc_vec2 lsq_gradient(const values& xs, const values& ys, const vc_vec2& theta) {
    // dE/dm = sum over i of 2 * (m*x_i + c - y_i) * x_i
    // dE/dc = sum over i of 2 * (m*x_i + c - y_i)
    vc_vec2 grad{.x = 0.0F, .y = 0.0F};
    for (std::size_t i = 0; i < xs.size(); ++i) {
        const float r = (theta.x * xs[i]) + theta.y - ys[i];
        grad.x += 2.0F * r * xs[i];
        grad.y += 2.0F * r;
    }
    return grad;
}

// ---- THE LEARNER'S SLOT 2: THE STEP SIZE FOR THE CROSS-CHECK ----------------
//
// Return the fixed step gradient_descent should run at on E.
//
// WHAT YOU ARE HANDED, IN PLAIN WORDS, because it decides the answer: the
// eigen-decomposition of the NORMAL-EQUATION TABLE
//
//     [ sum(x^2)   sum(x) ]
//     [ sum(x)     n      ]
//
// -- the left-hand side of section 16.4. That is NOT the Hessian of E.
// Section 16.7 says how the two are related, and section 7 of the same note
// says what a step-size boundary is made of. Both are needed.
//
// THIS IS AN APPLICATION, NOT A NEW DERIVATION. The rule is S4's (X4, note
// section 7), and the note already holds the relation the table needs
// (16.7). What is the learner's is putting the two together for this
// matrix.
//
// THE GATE (group 7): the run stops with gd_stop::gradient_small inside a
// 5000-step budget, the loss falls at every step (to rounding), and it
// lands on fit_line's answer -- and, on noise-free data, on the chosen
// line. It is not graded on speed.
//
// WHAT THE GATE CAN AND CANNOT SEE, so a pass is not over-read. It catches a
// step past the boundary: the walk diverges, or oscillates at the boundary
// and never settles. It CANNOT catch a step that is merely cautious -- a
// wrong formula that happens to land well inside the boundary converges and
// passes too. Measured at -O0 and -O3, each with fusing on, off and fast:
// steps from about 0.005 to 0.995 of the boundary pass (0.003 and 0.998 at
// the edges). Slower than that, the 5000-step budget runs out; at the
// boundary the walk never settles; past it, it diverges. So this is a
// safety check, not a proof of the formula; the formula is read at review.
float cross_check_step(const vc::math::vc_eigen_2x2& table) {
    // E's curvatures are twice the table's (E's Hessian = 2 x table, note
    // 16.7). Best fixed step 2 / (E's lambda_min + E's lambda_max), note
    // section 8.1: both multipliers equal in size. The 2s cancel against the
    // conversion. A first version skipped the conversion and diverged.
    return 1.0F / (table.lambda_major + table.lambda_minor);
}

// ---- fixtures ---------------------------------------------------------------

// X5's three points. Hand sums: n = 3, sum(x) = 3, sum(x^2) = 5, sum(y) = 8,
// sum(x*y) = 11, D = 6, so m = 9/6 and c = 7/6.
const values k_x5_x{0.0F, 1.0F, 2.0F};
const values k_x5_y{1.0F, 3.0F, 4.0F};

// y generated from a chosen line with NO noise. The answer is that line.
values on_line(const values& xs, float m, float c) {
    values ys;
    ys.reserve(xs.size());
    for (const float x : xs) {
        ys.push_back((m * x) + c);
    }
    return ys;
}

// A noisy fixture, for the properties of a fit that does NOT pass through
// its points. The "noise" is a fixed pattern, so every run sees the same
// numbers. Uneven spacing, uncentred, slope and intercept both non-trivial.
const values k_noisy_x{-3.0F, -1.5F, 0.25F, 1.0F, 2.5F, 4.0F};
const values k_noisy_y = [] {
    const values noise{0.30F, -0.20F, 0.10F, -0.40F, 0.25F, -0.05F};
    values ys = on_line(k_noisy_x, 1.2F, -0.7F);
    for (std::size_t i = 0; i < ys.size(); ++i) {
        ys[i] += noise[i];
    }
    return ys;
}();

// THE CROSS-CHECK FIXTURE, AND WHICH ONE IT IS, ON PURPOSE (section I.3).
// CENTRED: sum(x) = -2 - 1.5 + 0 + 1 + 2.5 = 0, so the bowl has no tilt and
// a correct gradient descent reaches the closed form inside a sane budget.
// The ill-conditioned bowl is S4's demo, where it is the point; here it would
// be noise inside a gate.
// NOT ISOTROPIC: sum(x^2) = 4 + 2.25 + 0 + 1 + 6.25 = 13.5 against n = 5,
// a ratio of 2.7. On a round bowl every curvature-based step formula gives
// the same number, so a formula built from the WRONG curvature could not
// overshoot and be caught -- S4's section I.7(2) lesson. (It still cannot
// catch one that is wrong and cautious; slot 2's comment says so.)
// The minimum is OFF the origin (slope near 0.8, intercept near 2) and the
// run starts far from it, so "did not move" and "arrived" differ.
const values k_gd_x{-2.0F, -1.5F, 0.0F, 1.0F, 2.5F};
const values k_gd_y = [] {
    const values noise{0.10F, -0.15F, 0.05F, 0.12F, -0.08F};
    values ys = on_line(k_gd_x, 0.8F, 2.0F);
    for (std::size_t i = 0; i < ys.size(); ++i) {
        ys[i] += noise[i];
    }
    return ys;
}();
const vc_vec2 k_gd_start{.x = -3.0F, .y = 6.0F}; // (m, c)

// ---- tolerances, stated once ------------------------------------------------
//
// RELATIVE TO THE QUANTITY'S OWN SCALE, never a fixed number. A slope is
// compared against its own size. An intercept is compared against its own
// size PLUS |m| * max|x|: the intercept is the line's height at x = 0, which
// for the far fixture is 10000 units away from every point, and a slope
// rounding of one part in 10^7 moves that extrapolated height by 10^-3. That
// is the geometry of the question, not slack in the gate.
//
// 1e-5 relative is about 80 float32 roundings: loose enough for any order of
// summation and any correct formula, tight enough that a wrong formula is
// nowhere near it. The 1e-3 floors never activate -- every fixture's slope
// is at least 0.3 in size -- and exist only so that a zero slope would not
// demand an exact zero.
bool slope_ok(float got, float want) {
    return std::abs(got - want) <= 1e-5F * std::max(std::abs(want), 1e-3F);
}

bool intercept_ok(float got, float want, float m, const values& xs) {
    float x_max = 0.0F;
    for (const float x : xs) {
        x_max = std::max(x_max, std::abs(x));
    }
    const float scale = std::abs(want) + (std::abs(m) * x_max);
    return std::abs(got - want) <= 1e-5F * std::max(scale, 1e-3F);
}

std::string show(const line_fit& f) {
    return "m = " + std::to_string(f.slope) +
           ", c = " + std::to_string(f.intercept);
}

} // namespace

int main() {
    // UNBUFFERED: ctest reads stdout through a pipe, and a throw that aborts
    // the run would otherwise lose every group header still in the buffer.
    std::cout << std::unitbuf;
    std::cout << std::fixed << std::setprecision(7);

    const auto run_group = [](const char* name,
                              const std::function<void()>& body) {
        try {
            body();
        } catch (const std::exception& e) {
            const std::string what = e.what();
            if (what.find("is NOT IMPLEMENTED") != std::string::npos) {
                ++g_skipped;
                std::cout << "  group " << name
                          << ": SKIPPED from here -- needs something that is "
                             "not written yet: "
                          << what << '\n';
                return;
            }
            ++g_failed;
            std::cout << "  group " << name << ": THREW on valid input -- "
                      << what << '\n';
        }
    };

    // ---- group 1: what fit_line rejects, and what it must NOT reject -------
    run_group("1", [&] {
        std::cout << "group 1: rejections\n";
        const values one{1.0F};
        check(rejects([&] { (void)fit(k_x5_x, values{1.0F, 3.0F}); }),
              "different lengths are rejected");
        check(rejects([&] { (void)fit(values{}, values{}); }),
              "no points are rejected");
        check(rejects([&] { (void)fit(one, one); }),
              "one point is rejected -- every line through it fits");
        const float nan = std::numeric_limits<float>::quiet_NaN();
        const float inf = std::numeric_limits<float>::infinity();
        check(rejects([&] { (void)fit(values{0.0F, nan, 2.0F}, k_x5_y); }),
              "a NaN x is rejected");
        check(rejects([&] { (void)fit(values{0.0F, inf, 2.0F}, k_x5_y); }),
              "an infinite x is rejected");
        check(rejects([&] { (void)fit(k_x5_x, values{1.0F, nan, 4.0F}); }),
              "a NaN y is rejected");
        check(rejects([&] { (void)fit(k_x5_x, values{1.0F, inf, 4.0F}); }),
              "an infinite y is rejected");

        // NO SPREAD. Seven copies of 0.7: summed in order in float32 and
        // divided by 7, the mean comes out one float32 step below 0.7. So
        // "the spread after subtracting the mean is exactly 0" is false for
        // that computation, and a test written that way lets a trough
        // through. (A mean computed exactly makes the spread exactly 0; the
        // gate then holds trivially.)
        const values stack(7, 0.7F);
        const values stack_y{1.0F, 2.0F, 3.0F, 4.0F, 5.0F, 6.0F, 7.0F};
        check(rejects([&] { (void)fit(stack, stack_y); }),
              "seven identical x-values are rejected -- no spread is a "
              "trough");

        // ...AND THE SAME TROUGH AT ZERO. Every x is 0, so any cutoff
        // measured against the size of the x-values is itself 0. "Spread
        // below the cutoff" is then 0 < 0, which is false, and the stack
        // gets through to a 0/0. The relative test has to hold at a zero
        // size as well. (Added 2026-12-11, found reviewing the first
        // fit_line: it returned NaN here.)
        check(rejects([&] { (void)fit(values{0.0F, 0.0F, 0.0F}, k_x5_y); }),
              "every x = 0 is rejected -- a cutoff relative to a zero size "
              "is zero");

        // ...AND ITS PAIR. Genuinely spread, just small: spaced a third of
        // the largest apart. Its squared spread is SMALLER than the stack's
        // as an in-order float32 mean leaves it, so a fixed cutoff on THAT
        // quantity that rejects the stack rejects this too. (Cutoffs on
        // other quantities still have a window; the header says why no
        // fixture closes it.) The third member is group 3's far fixture:
        // spread, just far away.
        const values tiny{1e-8F, 2e-8F, 3e-8F};
        line_fit t{};
        bool threw = false;
        try {
            t = fit(tiny, on_line(tiny, 2.0e7F, 1.0F));
        } catch (const vc::vc_exception& e) {
            threw = true;
            std::cerr << "  (it said: " << e.what() << ")\n";
        }
        check(!threw,
              "x = 1e-8, 2e-8, 3e-8 is NOT rejected -- it is spread, just "
              "small; a bowl has no natural scale");
        if (!threw) {
            check(slope_ok(t.slope, 2.0e7F) &&
                      intercept_ok(t.intercept, 1.0F, 2.0e7F, tiny),
                  "and it recovers the line it came from: " + show(t));
        }

        // Two points is the smallest legal input, and it is exactly
        // determined: the line through both.
        const values two_x{1.0F, 3.0F};
        const line_fit two = fit(two_x, values{2.0F, 8.0F});
        check(slope_ok(two.slope, 3.0F) &&
                  intercept_ok(two.intercept, -1.0F, 3.0F, two_x),
              "two points give the line through both: " + show(two));
    });

    // ---- group 2: the learner's own hand result ----------------------------
    run_group("2", [&] {
        std::cout << "group 2: X5, by hand\n";
        const line_fit f = fit(k_x5_x, k_x5_y);
        check(slope_ok(f.slope, 1.5F), "slope is 3/2: " + show(f));
        check(intercept_ok(f.intercept, 7.0F / 6.0F, 1.5F, k_x5_x),
              "intercept is 7/6, the line's height at x = 0 (8/3 would be "
              "its height at the centre of the data): " +
                  show(f));
        const float e =
            lsq_error(k_x5_x, k_x5_y, vc_vec2{.x = f.slope, .y = f.intercept});
        check(std::abs(e - (1.0F / 6.0F)) <= 1e-5F * (1.0F / 6.0F),
              "its E is 1/6, X5's hand value: " + std::to_string(e));
    });

    // ---- group 3: exact recovery from noise-free data ----------------------
    //
    // The independent anchor section I.3 asks for. One chosen line, four
    // placements of the same kind of data. The FAR placement is section
    // 16.8's float32 example: n*sum(x^2) and sum(x)^2 are both near 900
    // million, where float32 holds only multiples of 64, so an uncentred
    // float32 determinant -- truly 6 -- comes out NEGATIVE, never 6 (-32,
    // -41 or -64, depending on how it is written and fused). Read as "no
    // spread", it rejects valid data; used as a divisor, it returns a line
    // nowhere near the data. Both fail here.
    run_group("3", [&] {
        std::cout << "group 3: recovering a chosen line from noise-free data\n";
        struct placement {
            const char* name;
            values xs;
            float m;
            float c;
        };
        const placement cases[] = {
            {"uncentred, uneven spacing",
             {0.5F, 1.25F, 2.0F, 3.5F, 4.0F},
             -0.75F,
             2.5F},
            {"centred", {-2.0F, -0.5F, 0.0F, 1.0F, 1.5F}, -0.75F, 2.5F},
            {"far from zero, x = 10000 .. 10002",
             {10000.0F, 10001.0F, 10002.0F},
             0.5F,
             3.0F},
            // The same distance out, but mean(x) = 10001.333... is NOT a
            // float32 number, so centred x-values computed in float32 need
            // not add to exactly 0 -- and here they do not. 16.8's centred
            // formulas assume they do.
            {"far, with a mean that is not a float32 number: 10000, 10001, "
             "10003",
             {10000.0F, 10001.0F, 10003.0F},
             0.5F,
             3.0F},
        };
        for (const placement& p : cases) {
            const line_fit f = fit(p.xs, on_line(p.xs, p.m, p.c));
            const bool finite =
                std::isfinite(f.slope) && std::isfinite(f.intercept);
            check(finite && slope_ok(f.slope, p.m),
                  std::string(p.name) + ": slope recovered: " + show(f));
            check(finite && intercept_ok(f.intercept, p.c, p.m, p.xs),
                  std::string(p.name) + ": intercept recovered: " + show(f));
        }
    });

    // ---- group 4: what the best line IS, read off section 16 ---------------
    //
    // On data the line does NOT pass through. Each gate is a sentence from
    // the note, so a failure names the idea it broke.
    run_group("4", [&] {
        std::cout << "group 4: properties of the best line\n";
        const values& xs = k_noisy_x;
        const values& ys = k_noisy_y;
        const line_fit f = fit(xs, ys);

        // The size a rounding error is measured against: the misses are
        // differences of numbers this big.
        float y_scale = 0.0F;
        float xy_scale = 0.0F;
        double sx = 0.0;
        double sy = 0.0;
        double sum_r = 0.0;
        double sum_rx = 0.0;
        for (std::size_t i = 0; i < xs.size(); ++i) {
            const float r = (f.slope * xs[i]) + f.intercept - ys[i];
            y_scale += std::abs(ys[i]) + std::abs(f.slope * xs[i]) +
                       std::abs(f.intercept);
            xy_scale += (std::abs(ys[i]) + std::abs(f.slope * xs[i]) +
                         std::abs(f.intercept)) *
                        std::abs(xs[i]);
            sum_r += wide(r);
            sum_rx += wide(r) * wide(xs[i]);
            sx += wide(xs[i]);
            sy += wide(ys[i]);
        }
        const auto n = static_cast<double>(xs.size());
        check(std::abs(sum_r) <= 64.0 * wide(k_eps) * wide(y_scale),
              "16.6: the misses add to zero (" + std::to_string(sum_r) + ")");
        const std::string twist = "16.6: the misses, each times its x, add to "
                                  "zero -- no net twist (" +
                                  std::to_string(sum_rx) + ")";
        check(std::abs(sum_rx) <= 64.0 * wide(k_eps) * wide(xy_scale), twist);

        const double at_centre = (wide(f.slope) * (sx / n)) + wide(f.intercept);
        check(std::abs(at_centre - (sy / n)) <=
                  64.0 * wide(k_eps) * wide(y_scale) / n,
              "16.8: the line passes through (mean x, mean y)");

        // The bottom of the bowl: every neighbour scores worse.
        const float e0 =
            lsq_error(xs, ys, vc_vec2{.x = f.slope, .y = f.intercept});
        const float dm = 1e-2F * (1.0F + std::abs(f.slope));
        const float dc = 1e-2F * (1.0F + std::abs(f.intercept));
        bool lowest = true;
        for (const vc_vec2 d :
             {vc_vec2{.x = dm, .y = 0.0F}, vc_vec2{.x = -dm, .y = 0.0F},
              vc_vec2{.x = 0.0F, .y = dc}, vc_vec2{.x = 0.0F, .y = -dc}}) {
            const vc_vec2 t{.x = f.slope + d.x, .y = f.intercept + d.y};
            lowest = lowest && (lsq_error(xs, ys, t) > e0);
        }
        check(lowest, "16.3: nudging m or c either way raises E");

        // Sliding the data sideways changes where x = 0 is, not the line.
        constexpr float k_shift = 7.5F;
        values shifted = xs;
        for (float& x : shifted) {
            x += k_shift;
        }
        const line_fit s = fit(shifted, ys);
        check(slope_ok(s.slope, f.slope),
              "sliding x by 7.5 leaves the slope alone");
        check(intercept_ok(s.intercept, f.intercept - (f.slope * k_shift),
                           f.slope, shifted),
              "...and moves the intercept by -m * 7.5: same line, new origin");

        // Stretching x is a change of units: the slope divides by the stretch.
        constexpr float k_stretch = 4.0F;
        values stretched = xs;
        for (float& x : stretched) {
            x *= k_stretch;
        }
        const line_fit k = fit(stretched, ys);
        check(slope_ok(k.slope, f.slope / k_stretch),
              "stretching x by 4 divides the slope by 4");
        check(intercept_ok(k.intercept, f.intercept, k.slope, stretched),
              "...and leaves the intercept alone");
    });

    // ---- group 5: the learner's gradient, against E itself -----------------
    run_group("5", [&] {
        std::cout << "group 5: the gradient of E\n";
        const values& xs = k_noisy_x;
        const values& ys = k_noisy_y;
        // Points away from the minimum, with dE/dm and dE/dc of different
        // sizes, so a swapped pair cannot agree by accident.
        const vc_vec2 probes[] = {{.x = 0.0F, .y = 0.0F},
                                  {.x = 2.5F, .y = 1.0F},
                                  {.x = -1.0F, .y = 3.0F}};
        for (const vc_vec2& p : probes) {
            const vc_vec2 g = lsq_gradient(xs, ys, p);
            const double h = 1e-3;
            const double pm = wide(p.x);
            const double pc = wide(p.y);
            const double fd_m = (lsq_error_d(xs, ys, pm + h, pc) -
                                 lsq_error_d(xs, ys, pm - h, pc)) /
                                (2.0 * h);
            const double fd_c = (lsq_error_d(xs, ys, pm, pc + h) -
                                 lsq_error_d(xs, ys, pm, pc - h)) /
                                (2.0 * h);
            const double scale = std::hypot(fd_m, fd_c);
            const std::string at = "at (m, c) = (" + std::to_string(p.x) +
                                   ", " + std::to_string(p.y) + ")";
            check(std::abs(wide(g.x) - fd_m) <= 1e-4 * scale,
                  at + ": dE/dm = " + std::to_string(g.x) +
                      ", finite differences say " + std::to_string(fd_m));
            check(std::abs(wide(g.y) - fd_c) <= 1e-4 * scale,
                  at + ": dE/dc = " + std::to_string(g.y) +
                      ", finite differences say " + std::to_string(fd_c));
        }

        // At the closed form's answer the gradient vanishes: that is what
        // the normal equations ARE (section 16.4). Measured against the
        // gradient's size away from the minimum, not against a fixed number.
        const line_fit f = fit(xs, ys);
        const vc_vec2 g_far = lsq_gradient(xs, ys, probes[1]);
        const vc_vec2 g_min =
            lsq_gradient(xs, ys, vc_vec2{.x = f.slope, .y = f.intercept});
        check(vc::math::norm(g_min) <= 1e-5F * vc::math::norm(g_far),
              "the gradient vanishes at fit_line's answer -- the normal "
              "equations are 'gradient = 0'");
    });

    // ---- group 6: an independent solver -------------------------------------
    //
    // Eigen, in double, by column-pivoting QR on the data table [x, 1]. It
    // never forms sum(x^2) or the normal equations, so it shares no step with
    // the method under test.
    run_group("6", [&] {
        std::cout << "group 6: against Eigen's QR, in double\n";
        values far_x = k_noisy_x;
        for (float& x : far_x) {
            x += 500.0F;
        }
        struct named {
            const char* name;
            const values& xs;
            const values& ys;
        };
        const named cases[] = {
            {"noisy fixture", k_noisy_x, k_noisy_y},
            {"the same, slid to x near 500", far_x, k_noisy_y},
            {"the cross-check fixture", k_gd_x, k_gd_y}};
        for (const named& c : cases) {
            const auto n = static_cast<Eigen::Index>(c.xs.size());
            Eigen::MatrixXd table(n, 2);
            Eigen::VectorXd y(n);
            for (Eigen::Index i = 0; i < n; ++i) {
                table(i, 0) = wide(c.xs[static_cast<std::size_t>(i)]);
                table(i, 1) = 1.0;
                y(i) = wide(c.ys[static_cast<std::size_t>(i)]);
            }
            const Eigen::Vector2d want = table.colPivHouseholderQr().solve(y);
            const line_fit got = fit(c.xs, c.ys);
            // float32 against double: a few hundred float roundings at most,
            // scaled as the intercept tolerance above explains.
            const auto m = static_cast<float>(want(0));
            const auto b = static_cast<float>(want(1));
            check(std::abs(got.slope - m) <=
                      1e-4F * std::max(std::abs(m), 1e-3F),
                  std::string(c.name) + ": slope agrees: " + show(got) +
                      " vs Eigen m = " + std::to_string(want(0)));
            float x_max = 0.0F;
            for (const float x : c.xs) {
                x_max = std::max(x_max, std::abs(x));
            }
            check(std::abs(got.intercept - b) <=
                      1e-4F * (std::abs(b) + (std::abs(m) * x_max)),
                  std::string(c.name) + ": intercept agrees, vs Eigen c = " +
                      std::to_string(want(1)));
        }
    });

    // ---- group 7: the keystone -- S4's optimizer on the same E -------------
    run_group("7", [&] {
        std::cout << "group 7: gradient descent lands on the closed form\n";
        const values& xs = k_gd_x;
        const values& ys = k_gd_y;

        float sx = 0.0F;
        float sxx = 0.0F;
        for (const float x : xs) {
            sx += x;
            sxx += x * x;
        }
        const auto n = static_cast<float>(xs.size());
        const vc::math::vc_mat2 table{{{{{sxx, sx}}, {{sx, n}}}}};
        const vc::math::vc_eigen_2x2 te = vc::math::eigen_symmetric(table);
        check(sx == 0.0F, "the fixture is centred: sum(x) is exactly 0");
        check(std::abs((te.lambda_major / te.lambda_minor) - 2.7F) < 1e-5F,
              "...and not round: its two curvatures differ by 2.7");

        const float step = cross_check_step(te);
        report("your step: " + std::to_string(step));
        check(std::isfinite(step) && step > 0.0F,
              "the step is finite and positive");

        // HOW CLOSE IS CLOSE ENOUGH, FROM THE BOWL AND NOT FROM A GUESS. A
        // run stops when |grad| <= k_tol * |grad at the start|. On a bowl
        // whose gentlest curvature is lambda_min, a gradient that small means
        // the point is within |grad| / lambda_min of the bottom. Doubled, plus
        // a float floor.
        //
        // lambda_min is MEASURED FROM E ITSELF, by second differences in
        // double, and taken from Eigen -- not from the table slot 2 is handed.
        // E is a quadratic, so the differences are exact up to rounding, and
        // the tolerance borrows nothing from the relation slot 2 has to get
        // right. E's curvature depends on the x-values only, so one
        // measurement serves both walks below.
        const auto e_at = [&](double dm, double dc) {
            return lsq_error_d(xs, ys, wide(k_gd_start.x) + dm,
                               wide(k_gd_start.y) + dc);
        };
        const double e_mm =
            e_at(1.0, 0.0) - (2.0 * e_at(0.0, 0.0)) + e_at(-1.0, 0.0);
        const double e_cc =
            e_at(0.0, 1.0) - (2.0 * e_at(0.0, 0.0)) + e_at(0.0, -1.0);
        const double e_mc = (e_at(1.0, 1.0) - e_at(1.0, -1.0) -
                             e_at(-1.0, 1.0) + e_at(-1.0, -1.0)) /
                            4.0;
        Eigen::Matrix2d hessian;
        hessian << e_mm, e_mc, e_mc, e_cc;
        const Eigen::SelfAdjointEigenSolver<Eigen::Matrix2d> he(hessian);
        const auto lam_min_e = static_cast<float>(he.eigenvalues()(0));

        // HOW MUCH A FLOAT32 LOSS CAN WOBBLE. Near the bottom the true drop
        // per step is smaller than the rounding in computing E, so "the loss
        // fell" has to allow for that rounding -- and its size is set by the
        // numbers each miss is made of, |m*x|, |c| and |y| (up to about 4
        // here), not by E, which bottoms out near 0.055. A slack relative to
        // E alone fails correct runs; measured at review. Built in double:
        // a few roundings per miss, carried through the square, plus the sum.
        const auto loss_noise = [](const values& px, const values& py,
                                   const vc_vec2& t) {
            const double eps = wide(k_eps);
            double noise = 0.0;
            double e = 0.0;
            for (std::size_t i = 0; i < px.size(); ++i) {
                const double mx = wide(t.x) * wide(px[i]);
                const double size =
                    std::abs(mx) + std::abs(wide(t.y)) + std::abs(wide(py[i]));
                const double d = 4.0 * eps * size;
                const double miss = mx + wide(t.y) - wide(py[i]);
                noise += (2.0 * std::abs(miss) * d) + (d * d);
                e += miss * miss;
            }
            return noise + (static_cast<double>(px.size()) * eps * e);
        };

        // THE TOLERANCE, AND WHY IT IS NOT SMALLER. float32 stops moving the
        // iterate once step * |grad| is below half a step of the parameters
        // themselves, so a small or near-boundary step can freeze before
        // |grad| reaches a very small tolerance. 1e-6 did exactly that at
        // review; 1e-5 is reachable across the band slot 2's comment states.
        constexpr float k_tol = 1e-5F;
        constexpr std::size_t k_budget = 5000;
        const auto walk = [&](const std::string& what, const values& px,
                              const values& py, const vc_vec2& target,
                              float walk_step) {
            const gd_result w = vc::math::gradient_descent(
                [&](const vc_vec2& t) { return lsq_error(px, py, t); },
                [&](const vc_vec2& t) { return lsq_gradient(px, py, t); },
                k_gd_start,
                gd_config{.step = walk_step,
                          .max_iterations = k_budget,
                          .gradient_tolerance = k_tol});
            report(what + ": " + std::to_string(w.iterations) +
                   " steps, ended at m = " + std::to_string(w.x.x) +
                   ", c = " + std::to_string(w.x.y));

            check(w.stop == gd_stop::gradient_small,
                  what + ": it CONVERGED inside the budget -- not diverged, "
                         "not stalled");
            check(w.iterations > 1, what + ": it actually walked");
            bool falling = w.loss.size() == w.path.size() && !w.loss.empty();
            std::size_t rose_at = 0;
            for (std::size_t i = 1; falling && i < w.loss.size(); ++i) {
                const double slack = loss_noise(px, py, w.path[i - 1]) +
                                     loss_noise(px, py, w.path[i]);
                falling = wide(w.loss[i]) <= wide(w.loss[i - 1]) + slack;
                rose_at = falling ? 0 : i;
            }
            check(falling, what +
                               ": the loss fell at every step, to "
                               "rounding" +
                               (falling ? std::string()
                                        : " -- rose at step " +
                                              std::to_string(rose_at)));

            const vc_vec2 g0 = lsq_gradient(px, py, k_gd_start);
            const float reach = 2.0F * k_tol * vc::math::norm(g0) / lam_min_e;
            const float allow_m = reach + (64.0F * k_eps * std::abs(target.x));
            const float allow_c = reach + (64.0F * k_eps * std::abs(target.y));
            const float d_m = std::abs(w.x.x - target.x);
            const float d_c = std::abs(w.x.y - target.y);
            check(d_m <= allow_m, what + ": lands on the slope: off by " +
                                      std::to_string(d_m) + ", allowed " +
                                      std::to_string(allow_m));
            check(d_c <= allow_c, what + ": lands on the intercept: off by " +
                                      std::to_string(d_c) + ", allowed " +
                                      std::to_string(allow_c));
        };

        const line_fit closed = fit(xs, ys);
        walk("noisy data, against fit_line's answer", xs, ys,
             vc_vec2{.x = closed.slope, .y = closed.intercept}, step);
        // The independent anchor section I.3 asks of BOTH routes: noise-free
        // data from a chosen line, so the target is that line and not
        // another solver's answer.
        walk("noise-free data, against the line it came from", xs,
             on_line(xs, 0.8F, 2.0F), vc_vec2{.x = 0.8F, .y = 2.0F}, step);

        // RECONNAISSANCE, NOT A GATE: the step-size-policy block beside
        // section I.5(b) books S5 as a free experiment. The same data slid
        // to x near 20, at the step slot 2's formula picks for THAT table.
        // Section 16.8 predicts what happens; this prints it. It has its own
        // catch, so nothing here can fail the suite.
        try {
            values slid = xs;
            for (float& x : slid) {
                x += 20.0F;
            }
            float ssx = 0.0F;
            float ssxx = 0.0F;
            for (const float x : slid) {
                ssx += x;
                ssxx += x * x;
            }
            const vc::math::vc_mat2 stable{{{{{ssxx, ssx}}, {{ssx, n}}}}};
            const vc::math::vc_eigen_2x2 se = vc::math::eigen_symmetric(stable);
            const gd_result u = vc::math::gradient_descent(
                [&](const vc_vec2& t) { return lsq_error(slid, ys, t); },
                [&](const vc_vec2& t) { return lsq_gradient(slid, ys, t); },
                k_gd_start,
                gd_config{.step = cross_check_step(se),
                          .max_iterations = 5000,
                          .gradient_tolerance = k_tol});
            report("the same data slid to x near 20: curvature ratio " +
                   std::to_string(se.lambda_major / se.lambda_minor) + ", " +
                   std::to_string(u.iterations) + " steps, stopped by " +
                   (u.stop == gd_stop::gradient_small ? std::string("tolerance")
                    : u.stop == gd_stop::diverged ? std::string("divergence")
                                                  : std::string("the budget")));
        } catch (const std::exception& e) {
            report(std::string("the slid-data experiment did not run: ") +
                   e.what());
        }
    });

    std::cout << "22_lsq_fit: " << g_passed << " / " << (g_passed + g_failed)
              << " checks passed\n";
    if (g_skipped > 0) {
        std::cout << "   (" << g_skipped
                  << " group(s) SKIPPED -- something they need is not written "
                     "yet. A gate that never ran is not a gate that passed, "
                     "and 0 skipped is a week-11 close condition.)\n";
    }
    return g_failed == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
