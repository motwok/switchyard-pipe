// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

// Test builds can make library calls fail that never fail otherwise (TST-3).

#ifdef SWITCHYARD_PIPE_TEST_HOOKS
#include <string_view>

namespace swp::test {

bool fault(std::string_view point);
// Empty: no fault.
void set_fault(std::string_view point);

} // namespace swp::test

#define SWP_FAULT(point) ::swp::test::fault(point)
#else
#define SWP_FAULT(point) false
#endif
