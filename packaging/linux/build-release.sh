#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# Release build on the oldest supported glibc (BLD-1): run inside an AlmaLinux 8 container with the
# repository mounted at the same path as on the host, so that cpack can run on the host afterwards.
# Usage: build-release.sh <preset> <version>
set -eu
preset=$1
version=$2
cd "$(dirname "$0")/../.."
dnf install -y -q gcc-toolset-12-gcc-c++ gcc-toolset-12-binutils git curl zip unzip tar make perl \
    python3.11 python3.11-pip >/dev/null
python3.11 -m pip install -q "cmake==4.3.*" ninja
export PATH="/usr/local/bin:$PATH"
. /opt/rh/gcc-toolset-12/enable
[ "$(uname -m)" != aarch64 ] || export VCPKG_FORCE_SYSTEM_BINARIES=1
if [ -z "${VCPKG_ROOT:-}" ]; then
    export VCPKG_ROOT=/tmp/vcpkg
    git clone -q --filter=blob:none https://github.com/microsoft/vcpkg "$VCPKG_ROOT"
    "$VCPKG_ROOT/bootstrap-vcpkg.sh" -disableMetrics >/dev/null
fi
git config --global --add safe.directory "$PWD"
cmake --preset "$preset" -DSWITCHYARD_PIPE_VERSION="$version"
cmake --build --preset "$preset"
