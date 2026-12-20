<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Security policy

## Reporting a vulnerability

Do not open a public issue for security problems. Report them privately through
GitHub's [Security tab](https://github.com/TheSummerTriangle/tst-swap-miner/security/advisories/new)
or contact the maintainers privately through GitHub.

Include the affected version or commit, operating system, GPU and driver,
reproduction steps and sanitised diagnostics or logs. Never include private
keys, seed words, wallet secrets or unredacted pool credentials.

This is a best-effort volunteer project; there is no bug bounty or response SLA.

## Scope and safety

No public release has been published yet; reports apply to `main` and the next
package. Areas of interest include proof verification, pool protocol handling,
thermal protection and Guardian, local monitoring and Observatory, package and
update integrity, and credential handling.

The miner needs only a public wallet address. Local monitoring listens on
loopback only, and optional downloads ask first. Plain TCP pool connections
have no encryption; keep the miner and its pool on a network you trust.
