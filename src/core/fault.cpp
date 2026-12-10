// SPDX-License-Identifier: AGPL-3.0-or-later
#include "core/fault.hpp"

#ifdef SWITCHYARD_PIPE_TEST_HOOKS
#include <mutex>
#include <string>

namespace swp::test {

namespace {

std::mutex mutex;
std::string current;

} // namespace

bool fault(std::string_view point)
{
    std::lock_guard lock(mutex);
    return current == point;
}

void set_fault(std::string_view point)
{
    std::lock_guard lock(mutex);
    current = point;
}

} // namespace swp::test
#endif
