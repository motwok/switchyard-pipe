# SPDX-License-Identifier: AGPL-3.0-or-later
set(VCPKG_TARGET_ARCHITECTURE arm64)
set(VCPKG_CRT_LINKAGE static)
set(VCPKG_LIBRARY_LINKAGE static)
# Same toolset as the project (tools/win-env.cmd): libraries built with a newer STL do not link with v143.
if("$ENV{VCToolsVersion}" MATCHES "^14\\.4")
    set(VCPKG_PLATFORM_TOOLSET v143)
endif()
