# SPDX-License-Identifier: AGPL-3.0-or-later
# wolfSSL reduced to TLS 1.3 with Ed25519, X25519 and AES-128-GCM (E-35, spec BLD-3); see user_settings.h.
vcpkg_check_linkage(ONLY_STATIC_LIBRARY)

vcpkg_from_github(
  OUT_SOURCE_PATH SOURCE_PATH
  REPO wolfSSL/wolfssl
  REF v5.9.4-stable
  SHA512 a37624080dabb789f1f78acce758e9bdbbfad278bc73ab9ff3cdcd24d4aa9633daea1b82002bdf756219cd1d30da8083bdf1dfdc0c00d32565578ae288eb7e69
  HEAD_REF master)

file(COPY "${CMAKE_CURRENT_LIST_DIR}/user_settings.h" DESTINATION "${SOURCE_PATH}/wolfssl")
# Without assembly (WOLFSSL_ASM=no) the ASM language is not needed; MSVC has no ASM runtime setting.
vcpkg_replace_string("${SOURCE_PATH}/CMakeLists.txt" "LANGUAGES C ASM)" "LANGUAGES C)")

# The reproducible build uses GNU ar options (Dqc), which the ar of macOS does not know.
set(reproducible yes)
if(VCPKG_TARGET_IS_OSX)
  set(reproducible no)
endif()

vcpkg_cmake_configure(
  SOURCE_PATH "${SOURCE_PATH}"
  OPTIONS
    -DWOLFSSL_USER_SETTINGS=yes
    -DWOLFSSL_EXAMPLES=no
    -DWOLFSSL_CRYPT_TESTS=no
    -DWOLFSSL_CONFIG_H=no
    -DWOLFSSL_ASM=no
    -DWOLFSSL_X86_64_BUILD_ASM=no
    -DWOLFSSL_REPRODUCIBLE_BUILD=${reproducible}
    "-DCMAKE_C_FLAGS=-I${SOURCE_PATH}/wolfssl"
  OPTIONS_RELEASE
    -DWOLFSSL_DEBUG=no)

vcpkg_cmake_install()
vcpkg_cmake_config_fixup(CONFIG_PATH lib/cmake/wolfssl)
# Consumers see exactly the settings of the library: settings.h finds user_settings.h next to it, and
# options.h (generated from the CMake options, which user_settings.h replaces) only selects it.
file(INSTALL "${CMAKE_CURRENT_LIST_DIR}/user_settings.h" DESTINATION "${CURRENT_PACKAGES_DIR}/include/wolfssl/wolfcrypt")
file(WRITE "${CURRENT_PACKAGES_DIR}/include/wolfssl/options.h"
     "#ifndef WOLFSSL_OPTIONS_H\n#define WOLFSSL_OPTIONS_H\n#ifndef WOLFSSL_USER_SETTINGS\n#define WOLFSSL_USER_SETTINGS\n#endif\n#ifndef HAVE_LIMITS_H\n#define HAVE_LIMITS_H\n#endif\n#endif\n")

file(REMOVE_RECURSE "${CURRENT_PACKAGES_DIR}/debug/include" "${CURRENT_PACKAGES_DIR}/debug/share"
     "${CURRENT_PACKAGES_DIR}/bin" "${CURRENT_PACKAGES_DIR}/debug/bin" "${CURRENT_PACKAGES_DIR}/share/doc")
vcpkg_fixup_pkgconfig()
vcpkg_install_copyright(FILE_LIST "${SOURCE_PATH}/COPYING")
