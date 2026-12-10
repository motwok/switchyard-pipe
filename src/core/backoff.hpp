// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include <chrono>

namespace swp {

// Wait before attempt n >= 1 (B-11, CTL-4): n = 1: 0 .. 5 s; then 5, 10, 20, 40, 60 s with a factor
// 0.8 .. 1.2. r is uniform in [0, 1).
std::chrono::milliseconds backoff_delay(unsigned attempt, double r);

} // namespace swp
