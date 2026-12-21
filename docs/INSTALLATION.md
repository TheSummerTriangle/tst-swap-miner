<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Installation

TST Swap Miner is a folder you extract. There is no installer, no service and nothing to configure system-wide.
Your settings live in your user profile, outside the folder.

> [!NOTE]
> The first Early Access release is published and unsigned. To build from source instead, see [Build and verify](BUILD-RELEASE.md).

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

| System | Package |
|---|---|
| Linux x86_64 | **[tst-swap-miner-linux-x86_64.tar.zst](https://github.com/TheSummerTriangle/tst-swap-miner/releases/download/v2.3.0-early-access/tst-swap-miner-linux-x86_64.tar.zst)** |
| Windows x64 | **[tst-swap-miner-win64.zip](https://github.com/TheSummerTriangle/tst-swap-miner/releases/download/v2.3.0-early-access/tst-swap-miner-win64.zip)** |

All files, including `SHA256SUMS`, the provenance ZIP and the corresponding source, are on the [release page](https://github.com/TheSummerTriangle/tst-swap-miner/releases/tag/v2.3.0-early-access).

## Verify the download

Compare the SHA-256 of your download with [`SHA256SUMS`](https://github.com/TheSummerTriangle/tst-swap-miner/releases/download/v2.3.0-early-access/SHA256SUMS) on the release page. If they differ, delete the file and download it again.

```sh
sha256sum tst-swap-miner-linux-x86_64.tar.zst
```

```powershell
Get-FileHash .\tst-swap-miner-win64.zip -Algorithm SHA256
```

Packages are unsigned ([why](RELEASE-SIGNING.md)), so Windows may warn about an unknown publisher.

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
