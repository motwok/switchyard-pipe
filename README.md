# switchyard-pipe

[![Release](https://img.shields.io/github/v/release/motwok/switchyard-pipe)](https://github.com/motwok/switchyard-pipe/releases/latest)
![Platforms](https://img.shields.io/badge/platforms-windows%20%7C%20linux%20%7C%20macos%20(Apple%20Silicon)-blue)
[![License](https://img.shields.io/github/license/motwok/switchyard-pipe)](LICENSE)
[![Ko-fi](https://img.shields.io/badge/Ko--fi-Support%20Me-ff5e5b?logo=ko-fi&logoColor=white)](https://ko-fi.com/motwok)

Connects local pipes of two computers over the network: Windows named pipes and Unix sockets, on Windows,
Linux and macOS, in any combination. Every pipe connection gets its own TCP connection with TLS 1.3; both
sides identify themselves with Ed25519 keys.

> **Status:** in development (0.x).

## How it works

```mermaid
flowchart LR
  A[application] <-->|named pipe or Unix socket| C["switchyard-pipe [Client]"]
  C <-->|"TCP + TLS 1.3, one connection per pipe connection"| S["switchyard-pipe [Server]"]
  S <-->|named pipe or Unix socket| B[service]
```

- A `[Client]` creates the local pipe and waits; every application that connects gets its own connection to
  the partner. A `[Server]` connects to an existing pipe on its side.
- Trust rests only on the configured keys: no certificate authority, no certificate files, and a wrong
  system clock does not break a connection.
- A side behind NAT holds a control channel to its partner, so all connections are opened from the inside.
- An interrupted connection resumes without losing or duplicating data while the pipes stay open.

## Support Me

If switchyard-pipe helps you, you can support it: [Buy Me a Coffee](https://ko-fi.com/motwok)

## License

[GNU AGPL v3 or later](LICENSE). See [NOTICE](NOTICE).
