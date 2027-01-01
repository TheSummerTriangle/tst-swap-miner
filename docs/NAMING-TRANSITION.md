<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Naming transition: tst-miner to tst-swap-miner

The product is **TST Swap Miner**. Its canonical executable, package and per-user folder name is **`tst-swap-miner`**. The earlier name `tst-miner` keeps working.
This page records what changed, what deliberately did not, and what happens to existing installations. The legacy tree is retained; only the canonical copy is created once.

## What users can rely on

- Existing installations, saved profiles, launch scripts and shortcuts keep working with no action.
- Every package contains the launcher twice, byte for byte: `tst-swap-miner` (`.exe` on Windows) and `tst-miner` (`.exe`). The old name stays for at least two releases.
- Command-line options, the configuration schema, environment variables and machine-readable output are unchanged.

## Canonical names

| Surface | Now | Compatibility |
|---|---|---|
| Launcher | `tst-swap-miner`, `tst-swap-miner.exe` | `tst-miner`, `tst-miner.exe` ship as identical copies. `--version` prints the name it was started under, so scripts that parse `tst-miner 2.3.0-early-access` still work. |
| Packages | `tst-swap-miner-linux-x86_64.tar.zst`, `tst-swap-miner-win64.zip` | Earlier archives are unaffected and still verify against their own manifests. |
| Settings, preferences | `~/.config/tst-swap-miner`, `%APPDATA%\tst-swap-miner` | An existing `tst-miner` folder is safely copied once to the canonical folder. |
| Statistics | `~/.local/state/tst-swap-miner`, `%LOCALAPPDATA%\tst-swap-miner` | Same safe copy rule. |
| Autotune cache, private Aurel library | `~/.cache/tst-swap-miner`, `~/.local/share/tst-swap-miner` | Same safe copy rule; symlinks and unsupported entries are left untouched. |
| Terminal title | `TST Swap Miner` | Set for interactive console/setup sessions and by the launchers unless JSON output is requested. |
| Printed commands and messages | `tst-swap-miner ...` | Both names are accepted. |
| Setup's "Save and start mining" | Starts `tst-swap-miner` | Falls back to `tst-miner` if only that launcher is present. |

### Folder rule and safe migration

For each location (config, state, cache, data), in order:

1. The canonical `tst-swap-miner` directory exists: use it. It is never overwritten.
2. Otherwise an existing legacy `tst-miner` directory is copied once into a new
   sibling staging directory. Regular files and subdirectories are copied
   without overwriting, POSIX file/directory permission bits are preserved,
   symbolic links and unsupported entries are refused, and the legacy directory
   is retained untouched. Windows uses the per-user parent ACL and refuses
   reparse points. The completed tree is published atomically without replacing
   an existing canonical path; interruption before publication leaves the
   legacy directory authoritative.
3. If the copy cannot complete safely, the legacy directory stays in use so
   existing settings, statistics or private Aurel installs remain available.
4. A fresh installation creates `tst-swap-miner`.

The migration is idempotent: once `tst-swap-miner` exists, later runs use it
without recopying or changing timestamps/content. A conflict where both
directories exist is resolved in favor of the canonical directory and the
legacy directory is left alone. Explicit `--config`, `TST_MINER_CONFIG` and
`TST_MINER_PREFERENCES` paths are respected and are never replaced or migrated.
The migration never prints file contents or credentials.

The rule is `tst::naming::application_directory` in
[`include/tst/naming.hpp`](../include/tst/naming.hpp).

## Deliberately unchanged

These are machine-readable or tied to the repository name, so changing them would break consumers:

- Coordinator contract `tst-miner-coordinator-v1` and its `miner` field, and the diagnostics export format `tst-miner-diagnostics-v1`.
- Package manifest format ids `tst-miner-linux-x86_64-v1` and `tst-miner-windows-x64-v1`.
- Solver files `tst-miner-12g` and `tst-miner-8g` (and `.exe`), which the launcher selects internally.
- The corresponding-source archive `tst-miner-corresponding-source.tar.zst` and its internal `tst-miner/` root, and the release signing key name.
- Repository identity: the public repository is `TheSummerTriangle/tst-swap-miner`. User-facing download, issues and clone links use it; historical research receipts and the corresponding-source internal `tst-miner/` root keep their original names.

## What was changed to make the package contract consistent

`ship_package.py`, `ship_package_linux.py`, `ship_build_linux.py`, `tools/verify-release.py`, `tools/build-release.*`, `tools/make_source_archive.py` and `tools/verify-source-archive.py` now name `tst-swap-miner` as the launcher, ship the identical `tst-miner` copy, and verify that the two are byte-identical and report their own names.
The source manifest lists both launchers with the same inputs. No package was rebuilt for this change; the next release build produces the new names.

## Checks

`tst-naming-tests` (idempotent migration, conflict safety, permissions, launcher names, legacy state), `tst-config-tests` (discovery and explicit paths), the banner and title cases in `tst-console-display-tests`, `tests/check_launcher.py` (identity and terminal title under both names), and the distribution contracts `check_distribution.py`, `check_distribution_adversarial.py` and `check_ship_build.py`.

## Later

Retire the `tst-miner` compatibility launcher no sooner than two releases after the first `tst-swap-miner` package, with a release-note warning.
