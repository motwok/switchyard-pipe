// SPDX-License-Identifier: AGPL-3.0-or-later
#include "core/backoff.hpp"

namespace swp {

std::chrono::milliseconds backoff_delay(unsigned attempt, double r)
{
    if (attempt <= 1)
        return std::chrono::milliseconds(static_cast<long long>(r * 5000.0));
    double base = attempt >= 6 ? 60.0 : 5.0 * static_cast<double>(1u << (attempt - 2));
    return std::chrono::milliseconds(static_cast<long long>(base * 1000.0 * (0.8 + 0.4 * r)));
}

} // namespace swp
