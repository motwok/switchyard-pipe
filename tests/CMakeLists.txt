# SPDX-License-Identifier: AGPL-3.0-or-later
find_package(GTest CONFIG REQUIRED)
include(GoogleTest)

file(GLOB SWITCHYARD_PIPE_UNIT_TESTS CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/unit/*.cpp")
add_executable(unit_tests ${SWITCHYARD_PIPE_UNIT_TESTS})
target_link_libraries(unit_tests PRIVATE switchyard_pipe_core GTest::gtest GTest::gtest_main)
switchyard_pipe_target_settings(unit_tests)
gtest_discover_tests(unit_tests DISCOVERY_MODE PRE_TEST)
