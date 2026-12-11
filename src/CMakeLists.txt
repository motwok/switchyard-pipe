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
