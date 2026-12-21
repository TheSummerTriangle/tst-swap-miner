<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Installation

TST Swap Miner is a folder you extract. There is no installer, no service and nothing to configure system-wide.
Your settings live in your user profile, outside the folder.

> [!NOTE]
> The first Early Access release is published. These steps apply to the published package; to build
> from source instead, see [Build and verify](BUILD-RELEASE.md).

**On this page:** [Requirements](#requirements) · [Download](#download) · [Verify the download](#verify-the-download) ·
[Extract](#extract) · [Update](#update) · [Remove](#remove)

## Requirements

| | |
|---|---|
| **GPU** | An NVIDIA GeForce RTX 3080 with 12 GB is the qualified card. Others are not yet verified. See [Hardware](HARDWARE.md). |
| **Driver** | Official NVIDIA driver, R580 series or newer. You do not need the CUDA toolkit. |
| **Linux** | x86_64 with glibc 2.35 or newer (for example Ubuntu 22.04 or newer). |
| **Windows** | Windows x64. |
| **Also needed** | The address (`host:port`) of your [MicroPool](MICROPOOL.md) and the login it expects: a worker name for your own MicroPool, or a **public** wallet address if another pool asks for one. You do not need an account or a Swap node. |

> [!WARNING]
> Never enter a private key, view key, wallet password or recovery seed. TST Swap Miner only ever needs a pool login, which is a worker name or a public receiving address, depending on the pool.

## Download

Get the package for your system from [Releases](https://github.com/TheSummerTriangle/tst-swap-miner/releases):

| System | Package |
|---|---|
| Linux x86_64 | `tst-swap-miner-linux-x86_64.tar.zst` |
| Windows x64 | `tst-swap-miner-win64.zip` |

Names follow the [distribution contract](DISTRIBUTION.md) and may change before the first release.
The release also publishes the corresponding source archive, `SHA256SUMS` and a single provenance ZIP
containing the build receipt, source manifest, verification reports and qualification disclosures.

## Verify the download

Compare the SHA-256 of the file you downloaded with the value on the release page. If they differ, delete the file and download it again.

```sh
sha256sum tst-swap-miner-linux-x86_64.tar.zst
```

```powershell
Get-FileHash .\tst-swap-miner-win64.zip -Algorithm SHA256
```

Inside the package, `SHA256SUMS` and `manifest.json` cover every file. Release signing is designed but not yet in use ([details](RELEASE-SIGNING.md)),
so Windows may warn about an unknown publisher.

## Extract

```sh
mkdir tst-swap-miner
tar --zstd -xf tst-swap-miner-linux-x86_64.tar.zst -C tst-swap-miner
cd tst-swap-miner
./tst-swap-miner --diagnostics
```

```powershell
Expand-Archive .\tst-swap-miner-win64.zip -DestinationPath tst-swap-miner
cd tst-swap-miner
.\tst-swap-miner.exe --diagnostics
```

`--diagnostics` prints a local health report. It redacts credentials, needs no driver and never starts mining. Keep the program files together in one folder:
the launcher picks the right solver from your free GPU memory.

Then continue with the [Quick start](QUICK-START.md).

## Update

Download and verify the new package, extract it to a new folder and run it. Your profile is stored in your user profile, so it carries over:

| System | Settings file |
|---|---|
| Linux | `~/.config/tst-swap-miner/config.json` |
| Windows | `%APPDATA%\tst-swap-miner\config.json` |

Run `--setup` again at any time to change it.

**Coming from an earlier release?** Nothing to do. If a `tst-miner` folder already exists next to the new name (`~/.config/tst-miner`, `%APPDATA%\tst-miner`, and the matching state, cache and data folders), the miner keeps using it and never moves or deletes it. Only a first-time install creates `tst-swap-miner`. Packages also contain `tst-miner` (`tst-miner.exe`), an identical copy of the launcher, so existing scripts and shortcuts keep working.

## Remove

Stop the miner, then delete its folder. To remove your settings as well, delete `~/.config/tst-swap-miner` (Linux) or `%APPDATA%\tst-swap-miner` (Windows). An installation from an earlier release may still use folders named `tst-miner`; delete those instead.
If you turned on optional statistics, also delete `~/.local/state/tst-swap-miner` or `%LOCALAPPDATA%\tst-swap-miner`.
If you installed the optional [Aurel temperature library](AUREL-INSTALLER.md), remove it first with `./tst-swap-miner --remove-advanced-thermal`.

The miner installs no service, changes no system files and does not start by itself.
