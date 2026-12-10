#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# Writes SHA256SUMS for all release files in <dir> (PKG-4). Usage: checksums.sh <dir>
set -eu
cd "$1"
rm -f SHA256SUMS
files=$(ls | grep -E '\.(msi|zip|deb|rpm|pkg)$')
if command -v sha256sum >/dev/null; then
    sha256sum $files >SHA256SUMS
else
    shasum -a 256 $files >SHA256SUMS
fi
cat SHA256SUMS
