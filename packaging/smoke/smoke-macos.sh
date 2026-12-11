#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# Release smoke test (TST-6) as root: install the package from <dir>, check the version and the files, run two
# instances over loopback, uninstall. Usage: smoke-macos.sh <dir> <version>
set -eu
dir=$(cd "$1" && pwd)
version=$2
here=$(cd "$(dirname "$0")" && pwd)
support="/Library/Application Support/switchyard-pipe"
installer -pkg "$dir/switchyard-pipe-$version-macos-arm64.pkg" -target / >/dev/null
test "$(/usr/local/bin/switchyard-pipe --version)" = "switchyard-pipe $version"
test "$(stat -f %Lp /etc/switchyard-pipe)" = 700
test -f "$support/de.mo2000.switchyard-pipe.plist"
test -f "$support/example.conf"
plutil -lint "$support/de.mo2000.switchyard-pipe.plist" >/dev/null
sh "$here/smoke-unix.sh" /usr/local/bin/switchyard-pipe 47811
daemon=/Library/LaunchDaemons/de.mo2000.switchyard-pipe.smoke.plist
sed s/@NAME@/smoke/g "$support/de.mo2000.switchyard-pipe.plist" >"$daemon"
sh "$here/smoke-service.sh" /usr/local/bin/switchyard-pipe 47812 "launchctl bootstrap system $daemon" \
    "launchctl bootout system/de.mo2000.switchyard-pipe.smoke"
rm -f "$daemon"
# A package on macOS has no uninstaller: remove its files and the receipt.
pkgutil --only-files --files de.mo2000.switchyard-pipe | while IFS= read -r file; do rm -f "/$file"; done
rmdir "$support"
pkgutil --forget de.mo2000.switchyard-pipe >/dev/null
test ! -e /usr/local/bin/switchyard-pipe
echo "smoke test ok"
