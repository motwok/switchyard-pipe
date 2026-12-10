# Contributing to switchyard-pipe

Thanks for your interest in switchyard-pipe!

This project follows a [Code of Conduct](CODE_OF_CONDUCT.md); please be respectful.

> **Security issue?** Do **not** open a public issue; report it privately, see [SECURITY.md](SECURITY.md).

## Ways to contribute

- **Bug reports**: [open an issue](https://github.com/motwok/switchyard-pipe/issues)
- **Feature requests**: [open an issue](https://github.com/motwok/switchyard-pipe/issues)
- **Pull requests** are welcome, see below.

Ideas, reproductions and well-described problems are genuinely valuable too.

## Pull requests

switchyard-pipe runs as LocalSystem or root, accepts connections from the network and opens local pipes, so
every change is reviewed carefully before it is merged. To make that easy:

- For anything larger than a small fix, open an issue first so the approach can be agreed on.
- Keep a pull request focused on one change. Work on a branch of your fork and target `master`.
- Use a Conventional Commit style title, for example `feat: ...`, `fix: ...`, `docs: ...`.
- Write code, comments and documentation in English. C++20, the C++ standard library and operating system
  APIs; new dependencies need to be agreed in an issue first. No own cryptography.
- Do not put raw non-ASCII characters into source code; write them as escape sequences (`\uXXXX`).
  Translation catalogs are the exception.
- New or changed messages need both translations, en-US and de-DE.
- Diagrams in Markdown are Mermaid, not ASCII art.
- The build, including all tests and the smoke test, must be green and `clang-format` clean.
- Test coverage (all platforms combined) must stay at 100%; add tests with new code.

By submitting a pull request you agree that your contribution is licensed under the
**GNU AGPL v3** (see [LICENSE](LICENSE)).

## Writing a good bug report

Please include:

- **What happened** and **what you expected**.
- The **version** of switchyard-pipe on both sides.
- The **operating system** and **architecture** of both sides.
- The relevant **log lines** and the **configuration** without the `private_key` lines. Logs never contain
  private keys; never post one.
- **Steps to reproduce**, if you can; even rough ones help.

Remove host names, addresses or pipe names you do not want to make public before posting.

## Feature requests

Describe the problem you're trying to solve, not just a proposed solution; it helps find the best fit.
Note that not every request will be implemented; switchyard-pipe intentionally stays small and focused.

## Forking

switchyard-pipe is licensed under the **GNU AGPL v3** (see [LICENSE](LICENSE)). You are of course free to fork
and modify it under those terms.

## Support Me

If switchyard-pipe helps you, you can support it: [Buy Me a Coffee](https://ko-fi.com/motwok)
