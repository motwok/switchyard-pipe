# SPDX-License-Identifier: AGPL-3.0-or-later
find_package(GTest CONFIG REQUIRED)
include(GoogleTest)

file(GLOB SWITCHYARD_PIPE_UNIT_TESTS CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/unit/*.cpp")
add_executable(unit_tests ${SWITCHYARD_PIPE_UNIT_TESTS})
target_link_libraries(unit_tests PRIVATE switchyard_pipe_core GTest::gtest GTest::gtest_main)
if(TARGET switchyard_pipe_platform)
  target_link_libraries(unit_tests PRIVATE switchyard_pipe_platform)
endif()
switchyard_pipe_target_settings(unit_tests)
gtest_discover_tests(unit_tests DISCOVERY_MODE PRE_TEST)
add_test(NAME cli_version COMMAND switchyard-pipe --version)
set_tests_properties(cli_version PROPERTIES PASS_REGULAR_EXPRESSION "^switchyard-pipe ")

# Integration tests (TST-2): real instances of the program over loopback.
if(TARGET switchyard_pipe_platform)
  add_executable(integration_tests integration/harness.cpp integration/test_acceptance.cpp)
  target_link_libraries(integration_tests PRIVATE switchyard_pipe_platform GTest::gtest GTest::gtest_main)
  target_compile_definitions(integration_tests PRIVATE SWITCHYARD_PIPE_EXE="$<TARGET_FILE:switchyard-pipe>")
  switchyard_pipe_target_settings(integration_tests)
  add_dependencies(integration_tests switchyard-pipe)
  gtest_discover_tests(integration_tests DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 300 LABELS integration)
endif()
