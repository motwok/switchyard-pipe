# SPDX-License-Identifier: AGPL-3.0-or-later
# SWITCHYARD_PIPE_VERSION: set by CI; otherwise git describe; otherwise 0.0.0-dev.
if(NOT SWITCHYARD_PIPE_VERSION)
  find_package(Git QUIET)
  if(GIT_FOUND)
    execute_process(
      COMMAND "${GIT_EXECUTABLE}" describe --tags --always
      WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
      OUTPUT_VARIABLE _swp_describe
      OUTPUT_STRIP_TRAILING_WHITESPACE
      ERROR_QUIET
      RESULT_VARIABLE _swp_describe_result)
    if(_swp_describe_result EQUAL 0 AND _swp_describe)
      string(REGEX REPLACE "^v" "" SWITCHYARD_PIPE_VERSION "${_swp_describe}")
    endif()
  endif()
endif()
if(NOT SWITCHYARD_PIPE_VERSION)
  set(SWITCHYARD_PIPE_VERSION "0.0.0-dev")
endif()
message(STATUS "switchyard-pipe version: ${SWITCHYARD_PIPE_VERSION}")
