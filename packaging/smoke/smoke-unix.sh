#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# Shared part of the smoke tests (TST-6): two instances in the foreground over loopback, one record through
# the pipe and back. Usage: smoke-unix.sh <program> <port>
set -eu
program=$1
port=$2
here=$(cd "$(dirname "$0")" && pwd)
work=$(mktemp -d)
pids=""
cleanup() {
    for pid in $pids; do kill "$pid" 2>/dev/null || true; done
    for pid in $pids; do wait "$pid" 2>/dev/null || true; done
    for log in "$work"/*.log; do [ ! -e "$log" ] || { echo "--- ${log##*/}"; cat "$log"; }; done
    rm -rf "$work"
}
trap cleanup EXIT
a=$("$program" --genkey)
b=$("$program" --genkey)
a_private=$(echo "$a" | sed -n 's/^PrivateKey: //p')
a_public=$(echo "$a" | sed -n 's/^PublicKey: //p')
b_private=$(echo "$b" | sed -n 's/^PrivateKey: //p')
b_public=$(echo "$b" | sed -n 's/^PublicKey: //p')
cat >"$work/smoke-server.conf" <<CONF
[General]
listen_port = $port
listen = 127.0.0.1
log_level = DEBUG
[Server]
private_key = $a_private
public_key = $b_public
pipe_name = $work/echo.sock
CONF
cat >"$work/smoke-client.conf" <<CONF
[General]
log_level = DEBUG
[Client]
private_key = $b_private
public_key = $a_public
pipe_name = $work/app.sock
host = 127.0.0.1:$port
CONF
chmod 0600 "$work"/*.conf
"$program" "$work/smoke-server.conf" -t
"$program" "$work/smoke-client.conf" -t
python3 "$here/echo.py" serve "$work/echo.sock" &
pids="$pids $!"
i=0
while [ ! -S "$work/echo.sock" ] && [ $i -lt 300 ]; do
    sleep 0.1
    i=$((i + 1))
done
"$program" "$work/smoke-server.conf" -c 2>"$work/server.log" &
pids="$pids $!"
# The client fails pipe connections while the server is not listening yet.
i=0
until "$program" "$work/smoke-server.conf" status >/dev/null 2>&1; do
    i=$((i + 1))
    [ $i -lt 300 ] || { echo "server not ready"; exit 1; }
    sleep 0.1
done
"$program" "$work/smoke-client.conf" -c 2>"$work/client.log" &
pids="$pids $!"
python3 "$here/echo.py" send "$work/app.sock" "hello through switchyard-pipe"
"$program" "$work/smoke-client.conf" status
