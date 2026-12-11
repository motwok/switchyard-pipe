# SPDX-License-Identifier: AGPL-3.0-or-later
find_package(wolfssl CONFIG REQUIRED)

file(GLOB SWITCHYARD_PIPE_CATALOGS CONFIGURE_DEPENDS "${PROJECT_SOURCE_DIR}/l10n/*.po")
add_custom_command(
  OUTPUT "${SWITCHYARD_PIPE_GENERATED_DIR}/catalogs.inc"
  COMMAND "${CMAKE_COMMAND}" -DL10N=${PROJECT_SOURCE_DIR}/l10n -DOUT=${SWITCHYARD_PIPE_GENERATED_DIR}/catalogs.inc
          -P "${PROJECT_SOURCE_DIR}/cmake/GenCatalogs.cmake"
  DEPENDS ${SWITCHYARD_PIPE_CATALOGS} "${PROJECT_SOURCE_DIR}/cmake/GenCatalogs.cmake"
  COMMENT "Embedding the catalogs")

add_library(switchyard_pipe_core STATIC
  core/app.cpp
  core/backoff.cpp
  core/base64.cpp
  core/config.cpp
  core/der.cpp
  core/fault.cpp
  core/ini.cpp
  core/json.cpp
  core/engine.cpp
  core/keys.cpp
  core/link.cpp
  core/log.cpp
  core/message.cpp
  core/protocol.cpp
  tls/crypto_wolfssl.cpp
  tls/tls_wolfssl.cpp
  "${SWITCHYARD_PIPE_GENERATED_DIR}/catalogs.inc")
target_include_directories(switchyard_pipe_core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}" "${SWITCHYARD_PIPE_GENERATED_DIR}")
target_link_libraries(switchyard_pipe_core PUBLIC wolfssl::wolfssl)
switchyard_pipe_target_settings(switchyard_pipe_core)

add_executable(switchyard-pipe app/main.cpp)
target_link_libraries(switchyard-pipe PRIVATE switchyard_pipe_core)
switchyard_pipe_target_settings(switchyard-pipe)

if(WIN32)
  # Message table for the event log (LOG-1, L10N-2).
  get_filename_component(rc_dir "${CMAKE_RC_COMPILER}" DIRECTORY)
  find_program(SWITCHYARD_PIPE_MC mc HINTS "${rc_dir}" REQUIRED)
  set(mc_dir "${SWITCHYARD_PIPE_GENERATED_DIR}/messages")
  add_custom_command(
    OUTPUT "${mc_dir}/switchyard-pipe.rc"
    COMMAND "${CMAKE_COMMAND}" -DLOG=${CMAKE_CURRENT_SOURCE_DIR}/core/log.cpp -DL10N=${PROJECT_SOURCE_DIR}/l10n
            -DOUT=${mc_dir}/switchyard-pipe.mc -P "${PROJECT_SOURCE_DIR}/cmake/GenMessageTable.cmake"
    COMMAND "${SWITCHYARD_PIPE_MC}" -h "${mc_dir}" -r "${mc_dir}" "${mc_dir}/switchyard-pipe.mc"
    DEPENDS ${SWITCHYARD_PIPE_CATALOGS} core/log.cpp "${PROJECT_SOURCE_DIR}/cmake/GenMessageTable.cmake"
    COMMENT "Building the message table")
  target_sources(switchyard-pipe PRIVATE "${mc_dir}/switchyard-pipe.rc")
endif()

if(WIN32)
  add_library(switchyard_pipe_platform STATIC
    platform/windows/loop.cpp
    platform/windows/net.cpp
    platform/windows/pipes.cpp
    platform/windows/stream.cpp
    platform/windows/system.cpp
    platform/windows/win.cpp)
  target_link_libraries(switchyard_pipe_platform PUBLIC switchyard_pipe_core ws2_32 advapi32 secur32)
  switchyard_pipe_target_settings(switchyard_pipe_platform)
  target_link_libraries(switchyard-pipe PRIVATE switchyard_pipe_platform)
endif()

if(UNIX)
  find_package(Threads REQUIRED)
  set(SWITCHYARD_PIPE_POSIX_SOURCES
    platform/posix/api.cpp
    platform/posix/loop.cpp
    platform/posix/net.cpp
    platform/posix/pipes.cpp
    platform/posix/stream.cpp
    platform/posix/system.cpp)
  if(APPLE)
    list(APPEND SWITCHYARD_PIPE_POSIX_SOURCES platform/posix/poller_kqueue.cpp platform/posix/system_macos.cpp)
  else()
    list(APPEND SWITCHYARD_PIPE_POSIX_SOURCES platform/posix/poller_epoll.cpp platform/posix/system_linux.cpp)
  endif()
  add_library(switchyard_pipe_platform STATIC ${SWITCHYARD_PIPE_POSIX_SOURCES})
  target_link_libraries(switchyard_pipe_platform PUBLIC switchyard_pipe_core Threads::Threads)
  if(APPLE)
    target_link_libraries(switchyard_pipe_platform PUBLIC "-framework CoreFoundation")
  endif()
  switchyard_pipe_target_settings(switchyard_pipe_platform)
  target_link_libraries(switchyard-pipe PRIVATE switchyard_pipe_platform)
endif()

if(UNIX AND NOT APPLE)
  # Only glibc at run time (BLD-3); release programs are stripped (PKG-2).
  target_link_options(switchyard-pipe PRIVATE -static-libstdc++ -static-libgcc $<$<CONFIG:Release>:-s>)
endif()
