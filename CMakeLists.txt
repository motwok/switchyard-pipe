# SPDX-License-Identifier: AGPL-3.0-or-later
cmake_minimum_required(VERSION 3.28)

option(SWITCHYARD_PIPE_TESTS "Build the tests" OFF)
option(SWITCHYARD_PIPE_COVERAGE "Instrument for line coverage (GCC/Clang)" OFF)
option(SWITCHYARD_PIPE_TEST_HOOKS "Test build: replaceable clock and random values (TST-3)" OFF)

if(SWITCHYARD_PIPE_TESTS)
  list(APPEND VCPKG_MANIFEST_FEATURES tests)
endif()

project(switchyard-pipe LANGUAGES C CXX)
if(WIN32)
  enable_language(RC)
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
# One program without modules: static runtime (BLD-1).
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/src")

include(cmake/Version.cmake)
include(cmake/Warnings.cmake)

set(SWITCHYARD_PIPE_GENERATED_DIR "${CMAKE_BINARY_DIR}/generated")
file(MAKE_DIRECTORY "${SWITCHYARD_PIPE_GENERATED_DIR}")
configure_file(cmake/version.hpp.in "${SWITCHYARD_PIPE_GENERATED_DIR}/version.hpp" @ONLY)

add_subdirectory(src)
include(cmake/Packaging.cmake)

if(SWITCHYARD_PIPE_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()
