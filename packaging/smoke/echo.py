# SPDX-License-Identifier: AGPL-3.0-or-later
# Smoke test helper (TST-6) for Unix sockets.
#   serve <path>          echo server
#   hold <path>           server that reads and never answers or closes
#   send <path> <text>    sends the text and checks that it comes back
#   keep <path> <seconds> connects, sends 8 MiB in the background and keeps the connection open
import socket
import sys
import threading
import time

mode, path = sys.argv[1], sys.argv[2]


def connect():
    deadline = time.time() + 30
    while True:
        client = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        try:
            client.connect(path)
            return client
        except OSError:
            client.close()
            if time.time() > deadline:
                raise
            time.sleep(0.2)


if mode in ("serve", "hold"):
    server = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    server.bind(path)
    server.listen(4)
    held = []
    while True:
        conn, _ = server.accept()
        if mode == "hold":
            held.append(conn)
            continue
        with conn:
            while True:
                data = conn.recv(65536)
                if not data:
                    break
                conn.sendall(data)
elif mode == "keep":
    client = connect()

    def flood():
        try:
            client.sendall(b"x" * (8 << 20))
        except OSError:
            pass

    threading.Thread(target=flood, daemon=True).start()
    time.sleep(float(sys.argv[3]))
else:
    text = sys.argv[3].encode()
    client = connect()
    client.settimeout(30)
    client.sendall(text)
    got = b""
    while len(got) < len(text):
        data = client.recv(65536)
        if not data:
            break
        got += data
    client.close()
    if got != text:
        sys.exit(f"sent {text!r}, got {got!r}")
    print("round trip ok")
