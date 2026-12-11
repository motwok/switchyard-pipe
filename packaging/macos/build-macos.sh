#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# Builds switchyard-pipe-<version>-macos-arm64.pkg (PKG-3) from a built release tree.
# Usage: build-macos.sh <build dir> <version> <out dir>
set -eu
build=$(cd "$1" && pwd)
version=$2
mkdir -p "$3"
out=$(cd "$3" && pwd)
here=$(cd "$(dirname "$0")" && pwd)
top=$(cd "$here/../.." && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
id=de.mo2000.switchyard-pipe
root="$work/root"
support="$root/Library/Application Support/switchyard-pipe"
mkdir -p "$root/usr/local/bin" "$support" "$work/scripts"
install -m 0755 "$build/src/switchyard-pipe" "$root/usr/local/bin/switchyard-pipe"
strip -x "$root/usr/local/bin/switchyard-pipe"
install -m 0644 "$here/$id.plist" "$top/packaging/example.conf" "$top/LICENSE" "$top/NOTICE" "$support/"
install -m 0755 "$here/postinstall" "$work/scripts/postinstall"
pkgbuild --root "$root" --identifier "$id" --version "$version" --install-location / --scripts "$work/scripts" \
    --ownership recommended "$work/$id.pkg"
cat >"$work/distribution.xml" <<XML
<?xml version="1.0" encoding="utf-8"?>
<installer-gui-script minSpecVersion="2">
  <title>switchyard-pipe</title>
  <options customize="never" require-scripts="false" hostArchitectures="arm64"/>
  <domains enable_localSystem="true"/>
  <choices-outline>
    <line choice="default"/>
  </choices-outline>
  <choice id="default" title="switchyard-pipe">
    <pkg-ref id="$id"/>
  </choice>
  <pkg-ref id="$id" version="$version">$id.pkg</pkg-ref>
</installer-gui-script>
XML
productbuild --distribution "$work/distribution.xml" --package-path "$work" "$out/switchyard-pipe-$version-macos-arm64.pkg"
