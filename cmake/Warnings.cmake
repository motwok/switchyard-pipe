# SPDX-License-Identifier: AGPL-3.0-or-later
function(switchyard_pipe_target_settings target)
  target_compile_features(${target} PUBLIC cxx_std_20)
  if(MSVC)
    target_compile_options(${target} PRIVATE /W4 /WX /permissive- /utf-8 /Zc:__cplusplus)
    # Windows 7 SP1 / Server 2008 R2 SP1 is the oldest supported Windows; newer APIs are loaded at run time.
    target_compile_definitions(${target} PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS
                                                 _WIN32_WINNT=0x0601 WINVER=0x0601)
  else()
    target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic -Werror)
    if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS 13)
      # False positives of GCC 12 with -O2/-O3 in std::string concatenation (GCC bug 105329) and in
      # std::vector insertion into an empty vector (GCC bug 107852).
      target_compile_options(${target} PRIVATE -Wno-restrict -Wno-stringop-overflow)
    endif()
  endif()
  if(SWITCHYARD_PIPE_COVERAGE AND NOT MSVC)
    target_compile_options(${target} PRIVATE --coverage -O0 -fprofile-update=atomic)
    target_link_options(${target} PRIVATE --coverage)
  endif()
  if(SWITCHYARD_PIPE_TEST_HOOKS)
    target_compile_definitions(${target} PRIVATE SWITCHYARD_PIPE_TEST_HOOKS=1)
  endif()
endfunction()
