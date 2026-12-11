// Copyright (c) 2026 Shantanu Agarwal
// SPDX-License-Identifier: AGPL-3.0-only

#include "vc/math/vc_lsq.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>

#include "vc/core/vc_error_code.h"
#include "vc/core/vc_exception.h"
#include "vc/core/vc_scalar.h"

namespace vc::math {

line_fit fit_line(std::span<const vc::float32> xs,
                  std::span<const vc::float32> ys) {
    if (xs.size() != ys.size()) {
        throw vc::vc_exception(vc::vc_error_code::invalid_argument,
                               "fit_line: xs and ys must have the same length");
    }

    if (xs.size() < 2) {
        throw vc::vc_exception(vc::vc_error_code::invalid_argument,
                               "fit_line: at least two points are required");
    }

    for (std::size_t i = 0; i < xs.size(); ++i) {
        if (!std::isfinite(xs[i]) || !std::isfinite(ys[i])) {
            throw vc::vc_exception(vc::vc_error_code::invalid_argument,
                                   "fit_line: x and y values must be finite");
        }
    }

    auto size = static_cast<vc::float32>(xs.size());
    vc::float32 mean_x = 0.0F;
    vc::float32 mean_y = 0.0F;

    for (std::size_t i = 0; i < xs.size(); ++i) {
        mean_x += xs[i] / size;
        mean_y += ys[i] / size;
    }

    vc::float32 max_dev = 0.0F;
    vc::float32 max_x = 0.0F;
    vc::float32 sum_dev_squared = 0.0F;
    vc::float32 sum_dev_product = 0.0F;
    for (std::size_t i = 0; i < xs.size(); ++i) {
        vc::float32 dev_x = xs[i] - mean_x;
        // y is centred too, not only x. With only x centred, mean(y)
        // multiplies whatever the float32 centred x leave over, and the
        // large dx*y terms cancel in float32 (the 10000, 10001, 10003 case).
        vc::float32 dev_y = ys[i] - mean_y;
        max_dev = std::max(max_dev, std::abs(dev_x));
        max_x = std::max(max_x, std::abs(xs[i]));
        sum_dev_squared += dev_x * dev_x;
        sum_dev_product += dev_x * dev_y;
    }

    // No spread: the largest deviation from the mean is at most 10 times
    // eps * (largest |x|), which is about one float32 step at that size.
    // The window is wide -- seven copies of 0.7 deviate by about 0.7 of
    // those units, 10000..10002 by about 840 -- and 10 sits well inside
    // it. "<=", not "<": with every x = 0 both sides are 0.
    if (max_dev <=
        std::numeric_limits<vc::float32>::epsilon() * max_x * 10.0F) {
        throw vc::vc_exception(vc::vc_error_code::invalid_argument,
                               "fit_line: x-values have no spread");
    }

    vc::float32 slope = sum_dev_product / sum_dev_squared;
    // Back to the original x = 0: the centred intercept is mean(y), the
    // line's height at mean(x) (note 16.8).
    vc::float32 intercept = mean_y - slope * mean_x;
    return {.slope = slope, .intercept = intercept};
}

} // namespace vc::math
