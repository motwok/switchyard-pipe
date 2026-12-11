#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# Release smoke test (TST-6) as root: install the package from <dir>, check the version and the files, run two
# instances over loopback, uninstall. Usage: smoke-linux.sh <dir> <version>
set -eu
dir=$(cd "$1" && pwd)
version=$2
here=$(cd "$(dirname "$0")" && pwd)
if command -v apt-get >/dev/null; then
    apt-get install -y "$dir"/switchyard-pipe_*.deb >/dev/null
else
    dnf install -y "$dir"/switchyard-pipe-*.rpm >/dev/null
fi
test "$(switchyard-pipe --version)" = "switchyard-pipe $version"
test "$(stat -c %a /etc/switchyard-pipe)" = 700
test -f /usr/lib/systemd/system/switchyard-pipe@.service
# Listed, not tested on disk: minimal images leave out /usr/share/doc.
if command -v dpkg >/dev/null; then files=$(dpkg -L switchyard-pipe); else files=$(rpm -ql switchyard-pipe); fi
echo "$files" | grep -qx /usr/share/doc/switchyard-pipe/example.conf
sh "$here/smoke-unix.sh" /usr/bin/switchyard-pipe 47811
if [ -d /run/systemd/system ]; then
    # Type=notify: start returns after READY=1 (SVC-2).
    sh "$here/smoke-service.sh" /usr/bin/switchyard-pipe 47812 'systemctl start switchyard-pipe@smoke' \
        'systemctl stop switchyard-pipe@smoke'
    test "$(systemctl show -p Result --value switchyard-pipe@smoke)" = success
fi
if command -v apt-get >/dev/null; then
    apt-get purge -y switchyard-pipe >/dev/null
else
    dnf remove -y switchyard-pipe >/dev/null
fi
test ! -e /usr/bin/switchyard-pipe
test -d /etc/switchyard-pipe
echo "smoke test ok"
