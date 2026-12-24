# switchyard-pipe

[![Release](https://img.shields.io/github/v/release/motwok/switchyard-pipe)](https://github.com/motwok/switchyard-pipe/releases/latest)
![Platforms: windows, linux, macos (Apple Silicon)](https://img.shields.io/badge/platforms-windows%20%7C%20linux%20%7C%20macos%20(Apple%20Silicon)-blue)
[![License](https://img.shields.io/github/license/motwok/switchyard-pipe)](LICENSE)
[![Support me on Ko-fi](https://img.shields.io/badge/Ko--fi-Support%20Me-ff5e5b?logo=ko-fi&logoColor=white)](https://ko-fi.com/motwok)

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

## Installation

Packages are on the [releases page](https://github.com/motwok/switchyard-pipe/releases/latest); `SHA256SUMS`
lists their checksums.

| System | Package | Installs |
|---|---|---|
| Windows 7 SP1 / Server 2008 R2 and later, x64 and arm64 | `switchyard-pipe-X.Y.Z-<arch>.msi` | `%ProgramFiles%\switchyard-pipe\` (added to `PATH`), configuration folder `%ProgramData%\switchyard-pipe\Config\` |
| Linux with glibc 2.28 or later, x64 and arm64 | `.deb` or `.rpm` | `/usr/bin/switchyard-pipe`, the systemd unit `switchyard-pipe@.service`, configuration folder `/etc/switchyard-pipe/` |
| macOS 15 and later, Apple Silicon | `switchyard-pipe-X.Y.Z-macos-arm64.pkg` | `/usr/local/bin/switchyard-pipe`, the launchd template in `/Library/Application Support/switchyard-pipe/`, configuration folder `/etc/switchyard-pipe/` |

No package starts an instance or changes the firewall. The packages are not signed: on macOS, open the
package with a right-click and *Open* (or allow it under *System Settings > Privacy & Security*).

## Quick start

1. Create a key pair on each side: `switchyard-pipe --genkey`. The private key stays on its computer; give
   the public key to the partner.
2. Write a configuration file per side (see `example.conf` in the package). The file must be readable only
   by its owner (Linux, macOS: mode `0600`; Windows: only SYSTEM, Administrators and the running user).

   ```ini
   ; server side: offers the local pipe "db" to the partner
   [General]
   listen_port = 7000
   [Server]
   private_key = <server private key>
   public_key = <client public key>
   pipe_name = db
   ```

   ```ini
   ; client side: creates the local pipe "db" and connects to the server for every application
   [Client]
   private_key = <client private key>
   public_key = <server public key>
   pipe_name = db
   host = server.example.com:7000
   ```

3. Check it: `switchyard-pipe <file> -t`. Run it in the foreground: `switchyard-pipe <file> -c`.
4. While it runs: `switchyard-pipe <file> status` (or `status --json`).

A `pipe_name` without a path is a named pipe on Windows (`\\.\pipe\<name>`) and a Unix socket in the socket
directory on Linux and macOS (`/run/switchyard-pipe` or `$XDG_RUNTIME_DIR/switchyard-pipe`,
`/tmp/switchyard-pipe` or `$TMPDIR/switchyard-pipe`); a path names a Unix socket on every system.

## Running as a service

Each instance has a name and reads its configuration from the configuration folder: `<name>.conf`.

- **Windows** (as administrator): `switchyard-pipe --register-service <name>` checks
  `%ProgramData%\switchyard-pipe\Config\<name>.conf`, registers the service `switchyard-pipe@<name>` and
  starts it. `switchyard-pipe --unregister-service <name>` stops and removes it. Uninstalling the MSI stops
  the services but leaves them registered; remove them with `--unregister-service` first. The instances
  write to the event log (source `switchyard-pipe`).
- **Linux**: `systemctl enable --now switchyard-pipe@<name>` runs `/etc/switchyard-pipe/<name>.conf`; the log
  is in the journal (`journalctl -u switchyard-pipe@<name>`).
- **macOS**: create a LaunchDaemon from the template and load it:

  ```sh
  sudo sed 's/@NAME@/<name>/g' "/Library/Application Support/switchyard-pipe/de.mo2000.switchyard-pipe.plist" \
    | sudo tee /Library/LaunchDaemons/de.mo2000.switchyard-pipe.<name>.plist >/dev/null
  sudo launchctl bootstrap system /Library/LaunchDaemons/de.mo2000.switchyard-pipe.<name>.plist
  ```

  `sudo launchctl bootout system/de.mo2000.switchyard-pipe.<name>` stops it. The log is in the unified log
  (subsystem `de.mo2000.switchyard-pipe`).

## Support Me

If switchyard-pipe helps you, you can support it: [Buy Me a Coffee](https://ko-fi.com/motwok)

## License

[GNU AGPL v3 or later](LICENSE). See [NOTICE](NOTICE).
