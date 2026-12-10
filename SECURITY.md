# Security Policy

switchyard-pipe runs as LocalSystem or root, accepts connections from the network and opens local pipes,
optionally as another account. That makes it security-sensitive by nature, and reports are taken
seriously.

## Reporting a vulnerability

**Please report vulnerabilities privately; do not open a public issue, pull request, or discussion for a
security problem.**

Use **GitHub's private vulnerability reporting**:

1. Go to the repository's **Security** tab ->
   **[Report a vulnerability](https://github.com/motwok/switchyard-pipe/security/advisories/new)**.
2. Describe the issue with enough detail to reproduce and assess it.

This keeps the report private between you and the maintainer and integrates with GitHub Security
Advisories for a coordinated fix and disclosure.

### What to include

- A clear description of the vulnerability and its **impact**.
- **Steps to reproduce** (or a proof of concept).
- Affected **version** and your **operating systems**.
- Any suggested mitigation, if you have one.

## What to expect

This is a single-maintainer project, so responses are best-effort rather than bound to a fixed SLA. You
can expect an acknowledgement of your report, an assessment, and, for confirmed issues, a coordinated fix
and disclosure. Credit is given to reporters who want it.

Please give a reasonable amount of time for a fix before any public disclosure.

## Supported versions

Only the **latest release** receives security fixes. Older releases are not patched; please update to
the newest one.

| Version | Supported |
|---|---|
| Latest release | yes |
| Older releases | no |

## Automatic dependency releases

Updates of switchyard-pipe's dependencies are merged automatically once their checks pass. The automatic
updates cover the libraries built into the program, the build tools and the test framework. Details:
[RELEASING.md](RELEASING.md#dependency-updates).

## Known limits (by design)

These are documented properties, **not** vulnerabilities on their own:

- **Trust is the key:** whoever holds a configured `private_key` is that side. There is no certificate
  authority and no revocation; to lock a key out, remove its `public_key` from the configuration and
  restart the instance.
- The **configuration file** holds private keys. switchyard-pipe refuses to start unless only its owner
  (or root) can read it, on Windows only administrators and SYSTEM. Administrators and root can read the
  keys.
- **Certificates** are only a wrapper for the public key: name, issuer, self-signature and validity are
  ignored on purpose, so a wrong system clock does not break a connection.
- The **TLS server name** carries a fingerprint of the expected public key, not a secret; an observer can
  see which key a connection asks for.
- **Unauthenticated connections** are limited in number and closed after `connect_timeout`; an attacker
  who can reach the port can still occupy these slots and delay new connections.
- **Impersonation:** a `[Server]` with `impersonate_user` opens its pipe as that account. Anyone who can
  connect with the matching key acts with the rights of that account on the pipe.
- **Local pipes** are protected by the rights of the operating system (`pipe_mode`, `pipe_owner`,
  `pipe_group` for Unix sockets). Every local process allowed to connect to a `[Client]` pipe reaches the
  partner.

Genuine security issues include, for example: a connection accepted with a key that is not configured; a
pipe opened before authentication; data of one pipe connection reaching another; a connection resumed by
another peer; private keys appearing in logs or in the status; reading the configuration without the
required rights; or a crash or hang caused by data from the network.
