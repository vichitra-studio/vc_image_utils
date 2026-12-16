// Copyright (c) 2026 Shantanu Agarwal
// SPDX-License-Identifier: AGPL-3.0-only

// poisson_iter's three sweeps, checked BIT-EXACTLY against a naive reference
// at the sizes where a wrapped loop goes wrong.
//
// WHAT THIS IS FOR. A sweep is easy to get subtly wrong in exactly the cases a
// 64x64 example never meets -- a 1-wide or 1-tall image, where a pixel is its
// own neighbour; a 2-wide or 2-tall one, where both neighbours on an axis are
// the same pixel; a non-square one, where width and height can be confused. And
// the failures are quiet: a pixel visited twice or out of order in Gauss-Seidel
// changes the answer by a plausible amount. It also pins any later rewrite of
// the loops (the interior fast path vc_poisson.cpp has a TODO for) to today's
// output.
//
// The reference here is as dumb as it can be: plain raster loops and
// hand-written `%` wraps, the same term order as the library (x+1, x-1, y+1,
// y-1) and the same per-pixel arithmetic, so the result must match to the last
// bit rather than to a tolerance. Gauss-Seidel updates in place; red-black runs
// its two parity passes in place; Jacobi reads one buffer and writes another.
//
// WHAT THE LIBRARY DOES AROUND A SWEEP, MIRRORED EXACTLY: after every sweep it
// subtracts the plane's mean (summed in double, rounded to float, subtracted in
// float), and it records the relative residual -- accumulated in double, over
// the same raster order, scaled by f's own RMS -- before any sweep and after
// each one. The reference does both the same way, which is why the residual
// history can be compared bit-exactly too.
//
// f IS EXACTLY ZERO-SUM AND DELIBERATELY NOT DYADIC. Elements 2j and 2j+1
// are +a and -a with a = k/7, so the sum is exactly zero (the double
// accumulation in require_zero_mean sees +a and -a cancel) and the zero-mean
// precondition holds with no tolerance argument -- but k/7 is not a binary
// fraction, so every sweep rounds. That matters: a small integer pattern keeps
// jacobi and red-black values multiples of 1/4096 after three sweeps, where
// float addition is EXACT and therefore order-independent, so a reordered sum
// or a float residual accumulator would pass them and fail only gauss_seidel.
// With rounding in every term, the term order and the accumulator width are
// load-bearing for all three methods. The last element of an odd count is 0.
// At 1x1 that forces f = 0, which is accepted and converges at once; it has its
// own test below and is not in the sweep lists, since it never sweeps.

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <string_view>
#include <utility>
#include <vector>

#include "doctest/doctest.h"
#include "vc/core/vc_error_code.h"
#include "vc/core/vc_exception.h"
#include "vc/core/vc_image.h"
#include "vc/core/vc_image_writer.h"
#include "vc/core/vc_pixel_buffer.h"
#include "vc/core/vc_types.h"
#include "vc/pixelops/vc_poisson.h"

namespace {

using vc::pixelops::poisson_sweep;

// vc_poisson.cpp's k_rms_floor is a FLOAT constant promoted to double where it
// is used; mirror that, not the double nearest 1e-12.
constexpr double k_rms_floor = static_cast<double>(1e-12F);

struct size2 {
    vc::image_dim w;
    vc::image_dim h;
};

// Deterministic, exactly zero-sum, non-dyadic. `seed` varies the pattern per
// channel so that two channels carry different problems.
std::vector<float> make_f(size2 sz, unsigned seed) {
    const std::size_t n = static_cast<std::size_t>(sz.w) * sz.h;
    std::vector<float> v(n, 0.0F);
    for (std::size_t i = 0; i + 1 < n; i += 2) {
        const auto k = static_cast<float>(1 + ((i * 5 + seed * 3) % 7));
        const float a = k / 7.0F;
        v[i] = a;
        v[i + 1] = -a;
    }
    return v;
}

// A `channels`-channel image whose channel c holds f[c], interleaved.
vc::vc_image image_of(size2 sz, const std::vector<std::vector<float>>& f) {
    const auto channels = static_cast<vc::channel_count>(f.size());
    vc::vc_image_writer out{sz.w, sz.h, channels, vc::buf_f32{0.0F}};
    for (vc::channel_count c = 0; c < channels; ++c) {
        for (vc::image_dim y = 0; y < sz.h; ++y) {
            for (vc::image_dim x = 0; x < sz.w; ++x) {
                out.at<vc::buf_f32>(x, y, c) =
                    f[c][(static_cast<std::size_t>(y) * sz.w) + x];
            }
        }
    }
    return std::move(out).seal();
}

// The four wrapped neighbours, by hand, in the library's term order.
float ref_neighbours(const std::vector<float>& p,
                     size2 sz,
                     vc::image_dim x,
                     vc::image_dim y) {
    const std::size_t w = sz.w;
    const std::size_t h = sz.h;
    return p[(static_cast<std::size_t>(y) * w) + ((x + 1) % w)] +
           p[(static_cast<std::size_t>(y) * w) + ((x + w - 1) % w)] +
           p[(((y + 1) % h) * w) + x] + p[(((y + h - 1) % h) * w) + x];
}

// One update of one pixel: (neighbours - f) / 4.
float ref_update(const std::vector<float>& src,
                 const std::vector<float>& f,
                 size2 sz,
                 vc::image_dim x,
                 vc::image_dim y) {
    const auto i = (static_cast<std::size_t>(y) * sz.w) + x;
    return (ref_neighbours(src, sz, x, y) - f[i]) / 4.0F;
}

void ref_subtract_mean(std::vector<float>& p) {
    double sum = 0.0;
    for (const float v : p) {
        sum += static_cast<double>(v);
    }
    const auto mean = static_cast<float>(sum / static_cast<double>(p.size()));
    for (float& v : p) {
        v -= mean;
    }
}

double ref_rms(const std::vector<float>& p) {
    double ssq = 0.0;
    for (const float v : p) {
        const auto d = static_cast<double>(v);
        ssq += d * d;
    }
    return std::sqrt(ssq / static_cast<double>(p.size()));
}

double ref_residual(const std::vector<float>& phi,
                    const std::vector<float>& f,
                    size2 sz,
                    double f_rms) {
    double ssq = 0.0;
    for (vc::image_dim y = 0; y < sz.h; ++y) {
        for (vc::image_dim x = 0; x < sz.w; ++x) {
            const auto i = (static_cast<std::size_t>(y) * sz.w) + x;
            const auto n_sum = ref_neighbours(phi, sz, x, y);
            const auto lap = n_sum - (4.0F * phi[i]);
            const auto d = static_cast<double>(f[i] - lap);
            ssq += d * d;
        }
    }
    return std::sqrt(ssq / static_cast<double>(phi.size())) /
           std::max(f_rms, k_rms_floor);
}

struct ref_result {
    std::vector<float> phi;
    std::vector<float> residual;
};

// The naive solver. `tolerance` is 0 in these tests, so it stops only on an
// exactly-zero residual, which the library does too.
ref_result ref_solve(size2 sz,
                     const std::vector<float>& f,
                     poisson_sweep sweep,
                     unsigned max_sweeps) {
    std::vector<float> cur(f.size(), 0.0F);
    const double f_rms = ref_rms(f);
    ref_result r;
    r.residual.push_back(static_cast<float>(ref_residual(cur, f, sz, f_rms)));
    bool converged = r.residual.back() <= 0.0F;
    for (unsigned s = 0; s < max_sweeps && !converged; ++s) {
        switch (sweep) {
        case poisson_sweep::jacobi: {
            std::vector<float> next(f.size(), 0.0F);
            for (vc::image_dim y = 0; y < sz.h; ++y) {
                for (vc::image_dim x = 0; x < sz.w; ++x) {
                    next[(static_cast<std::size_t>(y) * sz.w) + x] =
                        ref_update(cur, f, sz, x, y);
                }
            }
            cur = next;
            break;
        }
        case poisson_sweep::gauss_seidel:
            for (vc::image_dim y = 0; y < sz.h; ++y) {
                for (vc::image_dim x = 0; x < sz.w; ++x) {
                    cur[(static_cast<std::size_t>(y) * sz.w) + x] =
                        ref_update(cur, f, sz, x, y);
                }
            }
            break;
        case poisson_sweep::red_black:
            for (vc::image_dim parity = 0; parity < 2; ++parity) {
                for (vc::image_dim y = 0; y < sz.h; ++y) {
                    for (vc::image_dim x = (y + parity) & 1U; x < sz.w;
                         x += 2) {
                        cur[(static_cast<std::size_t>(y) * sz.w) + x] =
                            ref_update(cur, f, sz, x, y);
                    }
                }
            }
            break;
        }
        ref_subtract_mean(cur);
        r.residual.push_back(
            static_cast<float>(ref_residual(cur, f, sz, f_rms)));
        converged = r.residual.back() <= 0.0F;
    }
    r.phi = cur;
    return r;
}

const char* name_of(poisson_sweep s) {
    switch (s) {
    case poisson_sweep::jacobi:
        return "jacobi";
    case poisson_sweep::gauss_seidel:
        return "gauss_seidel";
    case poisson_sweep::red_black:
        return "red_black";
    }
    return "?";
}

// `channels` problems, one per channel, each compared against its own naive
// solve. Also asserts that every run performs the number of sweeps the test
// claims (history length sweeps + 1): a size that reaches a zero residual early
// would make the 2- and 3-sweep runs repeat sweep 1 and prove nothing more.
void check_against_reference(size2 sz,
                             poisson_sweep sweep,
                             unsigned channels = 1) {
    std::vector<std::vector<float>> f;
    for (unsigned c = 0; c < channels; ++c) {
        f.push_back(make_f(sz, c));
    }
    const auto img = image_of(sz, f);
    for (const unsigned sweeps : {1U, 2U, 3U}) {
        CAPTURE(sz.w);
        CAPTURE(sz.h);
        CAPTURE(name_of(sweep));
        CAPTURE(sweeps);
        const auto got = vc::pixelops::poisson_iter(img, sweep, sweeps, 0.0F);
        REQUIRE(got.residual.size() == channels);
        for (unsigned c = 0; c < channels; ++c) {
            CAPTURE(c);
            const auto want = ref_solve(sz, f[c], sweep, sweeps);
            REQUIRE(want.residual.size() == sweeps + 1U);

            // phi, bit for bit: == on floats, no tolerance. Visit order,
            // single visits and the wrap all show up here.
            for (vc::image_dim y = 0; y < sz.h; ++y) {
                for (vc::image_dim x = 0; x < sz.w; ++x) {
                    const auto i = (static_cast<std::size_t>(y) * sz.w) + x;
                    CAPTURE(x);
                    CAPTURE(y);
                    CHECK(got.phi.at<vc::buf_f32>(x, y, c) == want.phi[i]);
                }
            }

            // The residual history, bit for bit, and a full sweeps + 1 long.
            // relative_residual has its own loop, so a mistake there moves
            // this number even when phi is unaffected.
            REQUIRE(got.residual[c].size() == want.residual.size());
            for (std::size_t k = 0; k < want.residual.size(); ++k) {
                CAPTURE(k);
                CHECK(got.residual[c][k] == want.residual[k]);
            }
        }
    }
}

} // namespace

TEST_CASE("poisson_iter: jacobi matches a naive wrap reference bit-exactly at "
          "thin, tiny and non-square sizes") {
    // 1x5 and 5x1 are the 1-wide and 1-tall strips, where one axis wraps onto
    // the pixel itself; in 2x2, 2x6 and 6x2 every pixel wraps; 3x7 and 7x3
    // swap width and height; 8x6 is an ordinary size with an interior.
    // (1x1 never sweeps -- see its own test.)
    for (const size2 sz :
         {size2{1, 5}, size2{5, 1}, size2{2, 2}, size2{2, 6}, size2{6, 2},
          size2{3, 7}, size2{7, 3}, size2{8, 6}}) {
        check_against_reference(sz, poisson_sweep::jacobi);
    }
}

TEST_CASE("poisson_iter: gauss_seidel matches a naive wrap reference "
          "bit-exactly -- visit ORDER and single visits are pinned") {
    // Gauss-Seidel updates in place, so this is the test that notices a pixel
    // updated twice, or updated out of raster order.
    for (const size2 sz :
         {size2{1, 5}, size2{5, 1}, size2{2, 2}, size2{2, 6}, size2{6, 2},
          size2{3, 7}, size2{7, 3}, size2{8, 6}}) {
        check_against_reference(sz, poisson_sweep::gauss_seidel);
    }
}

TEST_CASE("poisson_iter: red_black matches a naive wrap reference "
          "bit-exactly at the even sizes it accepts") {
    // Red-black needs even width AND height, so the 1-wide, odd and 1x1 sizes
    // are rejected rather than run (below). What is left still covers the
    // sizes where every pixel wraps (2x2, 2x6, 6x2) and an ordinary one (8x6).
    for (const size2 sz :
         {size2{2, 2}, size2{2, 6}, size2{6, 2}, size2{8, 6}}) {
        check_against_reference(sz, poisson_sweep::red_black);
    }
}

TEST_CASE("poisson_iter: every channel is solved against its OWN f") {
    // Two channels with different problems, every valid method. The channels
    // are independent: a plane handed the wrong channel index, or channel 0's
    // plane solved twice, gives channel 1 the wrong answer and no error at
    // all, which is the bug class vc_poisson.cpp's comments describe. Both
    // channels' phi and both residual histories are compared.
    for (const auto sweep :
         {poisson_sweep::jacobi, poisson_sweep::gauss_seidel}) {
        check_against_reference(size2{7, 3}, sweep, 2);
        check_against_reference(size2{6, 2}, sweep, 2);
    }
    check_against_reference(size2{6, 2}, poisson_sweep::red_black, 2);
}

TEST_CASE("poisson_iter: red_black rejects every size with an odd axis, and "
          "the rejection is red_black's") {
    // The error CODE (invalid_argument) is shared with the zero-mean and dtype
    // rejections, so it cannot say WHICH check fired. Two things do: the same
    // image is accepted by jacobi (so f is fine and the sweep is the cause),
    // and the message names red_black.
    for (const size2 sz : {size2{1, 1}, size2{1, 5}, size2{5, 1}, size2{3, 7},
                           size2{7, 3}, size2{2, 3}, size2{3, 2}}) {
        const auto img = image_of(sz, {make_f(sz, 0)});
        CAPTURE(sz.w);
        CAPTURE(sz.h);
        CHECK_NOTHROW((void)vc::pixelops::poisson_iter(
            img, poisson_sweep::jacobi, 1, 0.0F));
        try {
            (void)vc::pixelops::poisson_iter(img, poisson_sweep::red_black, 1,
                                             0.0F);
            FAIL("red_black should have rejected an odd axis");
        } catch (const vc::vc_exception& e) {
            CHECK(e.code() == vc::vc_error_code::invalid_argument);
            CHECK(std::string_view{e.what()}.find("red_black") !=
                  std::string_view::npos);
        }
    }
}

TEST_CASE("poisson_iter: a 1x1 image is accepted, and is solved at once") {
    // The only zero-mean 1x1 image is f = 0, whose solution is phi = 0 and
    // whose residual starts at 0 (the denominator is floored, not 0/0). It
    // converges before any sweep, which is correct and not an error.
    const size2 sz{1, 1};
    const auto img = image_of(sz, {make_f(sz, 0)});
    const auto got =
        vc::pixelops::poisson_iter(img, poisson_sweep::jacobi, 3, 0.0F);
    CHECK(got.phi.at<vc::buf_f32>(0, 0, 0) == 0.0F);
    REQUIRE(got.residual.size() == 1);
    REQUIRE(got.residual[0].size() == 1);
    CHECK(got.residual[0][0] == 0.0F);
    CHECK(got.converged);
}
