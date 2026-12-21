<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Naming transition: tst-miner to tst-swap-miner

The product is **TST Swap Miner**. Its canonical executable, package and per-user folder name is **`tst-swap-miner`**. The earlier name `tst-miner` keeps working.
This page records what changed, what deliberately did not, and what happens to existing installations. Nothing is moved, copied or deleted automatically.

## What users can rely on

- Existing installations, saved profiles, launch scripts and shortcuts keep working with no action.
- Every package contains the launcher twice, byte for byte: `tst-swap-miner` (`.exe` on Windows) and `tst-miner` (`.exe`). The old name stays for at least two releases.
- Command-line options, the configuration schema, environment variables and machine-readable output are unchanged.

## Canonical names

| Surface | Now | Compatibility |
|---|---|---|
| Launcher | `tst-swap-miner`, `tst-swap-miner.exe` | `tst-miner`, `tst-miner.exe` ship as identical copies. `--version` prints the name it was started under, so scripts that parse `tst-miner 2.3.0-early-access` still work. |
| Packages | `tst-swap-miner-linux-x86_64.tar.zst`, `tst-swap-miner-win64.zip` | Earlier archives are unaffected and still verify against their own manifests. |
| Settings, preferences | `~/.config/tst-swap-miner`, `%APPDATA%\tst-swap-miner` | An existing `tst-miner` folder is used as is. |
| Statistics | `~/.local/state/tst-swap-miner`, `%LOCALAPPDATA%\tst-swap-miner` | Same rule. |
| Autotune cache, private Aurel library | `~/.cache/tst-swap-miner`, `~/.local/share/tst-swap-miner` | Same rule. |
| Printed commands and messages | `tst-swap-miner ...` | Both names are accepted. |
| Setup's "Save and start mining" | Starts `tst-swap-miner` | Falls back to `tst-miner` if only that launcher is present. |

### Folder rule

For each location (config, state, cache, data), in order:

1. `tst-swap-miner` exists: use it.
2. Otherwise `tst-miner` exists: use it.
3. Otherwise: create `tst-swap-miner`.

It is decided per location, so an established installation never loses settings, statistics or a private Aurel install. To adopt the new folder, move it yourself (for example `mv ~/.config/tst-miner ~/.config/tst-swap-miner`) with the miner stopped. If both exist, the new one wins and the old one is left alone.
The rule is `tst::naming::application_directory` in [`include/tst/naming.hpp`](../include/tst/naming.hpp).

## Deliberately unchanged

These are machine-readable or tied to the repository name, so changing them would break consumers:

- Coordinator contract `tst-miner-coordinator-v1` and its `miner` field, and the diagnostics export format `tst-miner-diagnostics-v1`.
- Package manifest format ids `tst-miner-linux-x86_64-v1` and `tst-miner-windows-x64-v1`.
- Solver files `tst-miner-12g` and `tst-miner-8g` (and `.exe`), which the launcher selects internally.
- The corresponding-source archive `tst-miner-corresponding-source.tar.zst` and its internal `tst-miner/` root, and the release signing key name.
- Repository history. This product lives in its own repository, `TheSummerTriangle/tst-swap-miner`, created as a clean snapshot (see [Provenance](PROVENANCE.md)). `TheSummerTriangle/tst-miner` is preserved with its full history; pinned build inputs still name it.

## What was changed to make the package contract consistent

`ship_package.py`, `ship_package_linux.py`, `ship_build_linux.py`, `tools/verify-release.py`, `tools/build-release.*`, `tools/make_source_archive.py` and `tools/verify-source-archive.py` now name `tst-swap-miner` as the launcher, ship the identical `tst-miner` copy, and verify that the two are byte-identical and report their own names.
The source manifest lists both launchers with the same inputs. No package was rebuilt for this change; the next release build produces the new names.

## Checks

`tst-naming-tests` (folder rule, launcher names, legacy statistics), the banner cases in `tst-console-display-tests`, `tests/check_launcher.py` (identity under both names), and the distribution contracts `check_distribution.py`, `check_distribution_adversarial.py` and `check_ship_build.py`.

## Later

Retire the `tst-miner` compatibility launcher no sooner than two releases after the first `tst-swap-miner` package, with a release-note warning.
