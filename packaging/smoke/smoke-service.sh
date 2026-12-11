#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# A-16 over the service manager (TST-4): the instance "smoke" runs as a service with an open data connection to
# an application that never reads; stopping the service takes at most shutdown_timeout (2 s) plus a margin.
# Usage: smoke-service.sh <program> <port> <start command> <stop command>
set -eu
program=$1
port=$2
start=$3
stop=$4
here=$(cd "$(dirname "$0")" && pwd)
work=$(mktemp -d)
chmod 0755 "$work"
pids=""
cleanup() {
    for pid in $pids; do kill "$pid" 2>/dev/null || true; done
    for pid in $pids; do wait "$pid" 2>/dev/null || true; done
    [ ! -e "$work/client.log" ] || { echo "--- client.log"; cat "$work/client.log"; }
    rm -rf "$work" /etc/switchyard-pipe/smoke.conf
}
trap cleanup EXIT
a=$("$program" --genkey)
b=$("$program" --genkey)
python3 "$here/echo.py" hold "$work/hold.sock" &
pids="$pids $!"
i=0
while [ ! -S "$work/hold.sock" ] && [ $i -lt 300 ]; do
    sleep 0.1
    i=$((i + 1))
done
cat >/etc/switchyard-pipe/smoke.conf <<CONF
[General]
listen_port = $port
listen = 127.0.0.1
shutdown_timeout = 2
[Server]
private_key = $(echo "$a" | sed -n 's/^PrivateKey: //p')
public_key = $(echo "$b" | sed -n 's/^PublicKey: //p')
pipe_name = $work/hold.sock
CONF
chmod 0600 /etc/switchyard-pipe/smoke.conf
cat >"$work/client.conf" <<CONF
[Client]
private_key = $(echo "$b" | sed -n 's/^PrivateKey: //p')
public_key = $(echo "$a" | sed -n 's/^PublicKey: //p')
pipe_name = $work/app.sock
host = 127.0.0.1:$port
CONF
chmod 0600 "$work/client.conf"
sh -c "$start"
i=0
until "$program" /etc/switchyard-pipe/smoke.conf status >/dev/null 2>&1; do
    i=$((i + 1))
    [ $i -lt 300 ] || { echo "service not ready"; exit 1; }
    sleep 0.1
done
"$program" "$work/client.conf" -c 2>"$work/client.log" &
pids="$pids $!"
python3 "$here/echo.py" keep "$work/app.sock" 120 &
pids="$pids $!"
i=0
# Stuck data (the application does not read) keeps the connection from ending on its own.
until "$program" /etc/switchyard-pipe/smoke.conf status --json 2>/dev/null | grep -Eq '"bytes_received":[0-9]{6,}'; do
    i=$((i + 1))
    [ $i -lt 300 ] || { echo "no data connection to the service"; exit 1; }
    sleep 0.1
done
before=$(python3 -c 'import time; print(int(time.time() * 1000))')
sh -c "$stop"
# Some service managers return before the process has ended.
while pgrep -f "/etc/switchyard-pipe/smoke.conf" >/dev/null; do sleep 0.05; done
after=$(python3 -c 'import time; print(int(time.time() * 1000))')
echo "service stopped in $((after - before)) ms"
[ $((after - before)) -le 4000 ]
echo "service stop ok"
