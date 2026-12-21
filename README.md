<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<p align="center">
  <img src="docs/assets/showcase/banner.svg" alt="TST Swap Miner. The geometric TST mark beside the product name." width="100%">
</p>

<p align="center">
  <strong><a href="https://github.com/TheSummerTriangle/tst-swap-miner/releases/download/v2.3.0-early-access/tst-swap-miner-linux-x86_64.tar.zst">Download for Linux</a></strong>
  &nbsp;·&nbsp;
  <strong><a href="https://github.com/TheSummerTriangle/tst-swap-miner/releases/download/v2.3.0-early-access/tst-swap-miner-win64.zip">Download for Windows</a></strong>
  &nbsp;·&nbsp;
  <a href="https://github.com/TheSummerTriangle/tst-swap-miner/releases/tag/v2.3.0-early-access">Release and checksums</a>
</p>

<p align="center">
  <strong>Open-source Swap (XWP) mining for NVIDIA GPUs.</strong><br>
  Zero developer fee. No account. Nothing runs in the cloud.<br>
  Mining solo? Pair it with <a href="https://github.com/TheSummerTriangle/tst-swap-micropool">TST Swap MicroPool</a>, your own personal pool.
</p>

<p align="center">
  <a href="#download"><strong>Download</strong></a> &nbsp;·&nbsp;
  <a href="#quick-start">Quick start</a> &nbsp;·&nbsp;
  <a href="#performance">Performance</a> &nbsp;·&nbsp;
  <a href="#hardware">Hardware</a> &nbsp;·&nbsp;
  <a href="docs/README.md">Documentation</a> &nbsp;·&nbsp;
  <a href="https://github.com/TheSummerTriangle/tst-swap-micropool">TST Swap MicroPool</a>
</p>

## Download

**Early Access 2.3.0** · NVIDIA GPU with an official driver (R580 or newer) · no CUDA toolkit needed

| System | Download |
|---|---|
| **Linux** x86_64, glibc 2.35+ | **[tst-swap-miner-linux-x86_64.tar.zst](https://github.com/TheSummerTriangle/tst-swap-miner/releases/download/v2.3.0-early-access/tst-swap-miner-linux-x86_64.tar.zst)** |
| **Windows** x64 | **[tst-swap-miner-win64.zip](https://github.com/TheSummerTriangle/tst-swap-miner/releases/download/v2.3.0-early-access/tst-swap-miner-win64.zip)** |

Verify the download with [`SHA256SUMS`](https://github.com/TheSummerTriangle/tst-swap-miner/releases/download/v2.3.0-early-access/SHA256SUMS) ([how](docs/INSTALLATION.md#verify-the-download)).
Also on the [release page](https://github.com/TheSummerTriangle/tst-swap-miner/releases/tag/v2.3.0-early-access): the [provenance ZIP](https://github.com/TheSummerTriangle/tst-swap-miner/releases/download/v2.3.0-early-access/tst-swap-miner-provenance.zip) (build receipt and verification reports) and the [corresponding source](https://github.com/TheSummerTriangle/tst-swap-miner/releases/download/v2.3.0-early-access/tst-miner-corresponding-source.tar.zst).

> [!NOTE]
> **The first Early Access release is published.** It is unsigned. Qualified so far: ten-minute live sessions on one RTX 3080 12 GB. Long endurance runs are not done yet.

## Quick start

Extract the package, open a terminal in its folder and run setup. Enter your [MicroPool](#tst-swap-micropool) address and a login, then choose **Save and start mining**.

**Linux**

```sh
./tst-swap-miner --setup
```

Next time, start your saved profile:

```sh
./tst-swap-miner --run --config ~/.config/tst-swap-miner/config.json --profile default
```

**Windows (PowerShell)**

```powershell
.\tst-swap-miner.exe --setup
```

Next time, start your saved profile:

```powershell
.\tst-swap-miner.exe --run --config "$env:APPDATA\tst-swap-miner\config.json" --profile default
```

Mining never starts until you choose it. Step by step: [Quick start guide](docs/QUICK-START.md).

## The Mocha console

<p align="center">
  <img src="docs/assets/showcase/console.png" alt="The TST Swap Miner console in a terminal: a startup checklist with profile, engine, GPU, driver, Guardian and pool; a live GPU line; and the GPU panel showing temperatures, power, clocks and protection limits, in Catppuccin Mocha colors." width="86%">
</p>

<p align="center">
  <sub>Rendered from fixture telemetry for a single RTX 3080. No GPU, pool or wallet was involved and the numbers are not a measurement. See <a href="docs/PROVENANCE.md">provenance</a>.</sub>
</p>

Keys: `H` performance, `G` GPU, `E` energy, `S` shares, `N` network, `P` pause, `R` resume, `Q` quit.
Missing sensors say so instead of showing zero. See the [console guide](docs/CONSOLE.md).

## Why TST Swap Miner

- **Zero developer fee, permanently.** The console says `dev fee 0%` at every start.
- **Two-screen setup.** A pool, a login, and you are mining.
- **Visible thermal protection.** [Guardian](docs/THERMAL-PROTECTION.md) pauses or stops mining at limits you see during setup. It never touches clocks, voltage, fans or power limits.
- **Checked work.** Every proof found on the GPU is verified again on the CPU.
- **Standalone and private.** No CUDA toolkit, node or account. It contacts only your pool, and you only ever enter a public address.
- **Open source.** GPL-3.0-or-later, with the corresponding source published with every package.

## Performance

<!-- BENCH-README:START -->
<p align="center">
  <img src="docs/assets/benchmarks/throughput.svg" alt="Horizontal bar chart of completed graphs per second by GPU: RTX 5090 32 GB 35.87; RTX 5080 16 GB 19.95; RTX 3090 Ti 24 GB 17.18 (partial); RTX 3090 24 GB 15.99; RTX 4070 12 GB 11.15; RTX 3070 8 GB 9.34; RTX 5060 Ti 16 GB 9.29; RTX 3060 Ti 8 GB 8.31; RTX A4000 16 GB 8.24. RTX 5060 8 GB has no measurement." width="640">
</p>
<!-- BENCH-README:END -->

Nine GPUs measured, in completed Cuckaroo29s graphs per second, about ten minutes each at stock settings with every graph checked against a golden reference. Hatched bars are partial. Efficiency, method and per-card status: **[Benchmarks](docs/BENCHMARKS.md)**.

**Live mining on an RTX 3080 12 GB** is measured separately: ten minutes to a [MicroPool](docs/MICROPOOL.md#two-micropools).

| Package | Graph rate | Accepted / rejected | Duration |
|---|---:|---:|---:|
| Windows x64 (final coin-layer build) | 15.52 g/s | 282 / 0 | 600 s |
| Linux x86_64 | 15.44 g/s | 145 / 0 | 600 s |

`g/s` is completed graphs per second, counting current-job work only (drivers 621.01 Windows, 620.70.10 Linux; Linux averaged 342 W). These are separate sessions, not a head-to-head, and **TST makes no comparison with other miners**.
Results describe the original release packages; the newest setup and console work has not had a full benchmark campaign. Method: [development status](docs/DEVELOPMENT-STATUS.md#hardware-and-performance), [benchmark methodology](docs/BENCHMARKS.md#measurement-protocol).

## Hardware

| GPU | Windows x64 | Linux x86_64 |
|---|---|---|
| **GeForce RTX 3080, 12 GB** | Qualified | Qualified |
| Other GeForce RTX 30, 40 and 50 cards | Built for; not yet verified on hardware | Standalone solver benchmarks passed on several models ([results](docs/BENCHMARKS.md)); live mining not yet verified |
| AMD and other vendors, mixed-vendor and multi-GPU rigs | Not supported | Not supported |

Detecting a card is not a support claim. On Windows, setup and MicroPool mining have been played through natively on the reference RTX 3080, a playtest rather than a new qualification. Memory, drivers and admission: [Hardware guide](docs/HARDWARE.md).

## Documentation

| Guide | Covers |
|---|---|
| [Installation](docs/INSTALLATION.md) | Requirements, download, checksum, update and removal |
| [Quick start](docs/QUICK-START.md) | From download to mining in a few minutes |
| [Configuration](docs/CONFIGURATION.md) | Profiles, settings and command-line options |
| [Hardware](docs/HARDWARE.md) | Supported GPUs, memory, drivers |
| [Thermal protection](docs/THERMAL-PROTECTION.md) | What Guardian does and how to set it up |
| [Troubleshooting](docs/TROUBLESHOOTING.md) | Common problems and what to try |
| [MicroPool](docs/MICROPOOL.md) | Mining to your own personal pool |

Contributors, auditors and anyone checking the evidence: [all documentation](docs/README.md).

## TST Swap MicroPool

<p align="center">
  <a href="https://github.com/TheSummerTriangle/tst-swap-micropool"><img src="docs/assets/showcase/wordmark-micropool.svg" alt="TST Swap MicroPool" width="320"></a>
</p>

[TST Swap MicroPool](https://github.com/TheSummerTriangle/tst-swap-micropool) is the companion personal pool: native C++ for Linux and Windows, zero developer fee,
a durable block ledger and the same Mocha console. It takes work from your own Swap node, so you mine solo with no public pool in between.

> **Early Access.** MicroPool 0.1.0 is an unsigned preview. Its mining protocol is plain TCP: keep it on a network you control.

[MicroPool download](https://github.com/TheSummerTriangle/tst-swap-micropool#download) · [Mainnet deployment guide](https://github.com/TheSummerTriangle/tst-swap-micropool/blob/main/docs/MAINNET-DEPLOYMENT.md) · [How the two connect](docs/MICROPOOL.md)

## Support

Questions and bug reports: [open an issue](https://github.com/TheSummerTriangle/tst-swap-miner/issues).
Please include the output of `tst-swap-miner --diagnostics`. It is a local report that redacts credentials and never starts mining.

## Support development

TST Swap Miner is free, open-source and permanently zero developer fee. Voluntary donations help support continued development and hardware testing.

Swap (XWP) donation address:

```text
fh2xTahFo6LTcHrFd6sDUaXiXn4u8TLQbQKRAXM3TouvZDhsaX3UMgFce2nFuKwmQAGpB8p3hU7c6A63dh3hLNsb1pMCXCwhH
```

## License

TST Swap Miner is licensed under **GPL-3.0-or-later**; see [LICENSE](LICENSE).
The zero-fee promise is project policy, not an extra restriction on your GPL rights.
Upstream components keep their own licenses: see the [license audit](docs/LICENSE-AUDIT.md).
Public pool fees and blockchain transaction fees are charged by others and are not developer fees.

<p align="center">
  <img src="docs/assets/showcase/mark.svg" alt="" width="36"><br>
  <sub>Made by The Summer Triangle. Copyright © 2026 TST Swap Miner contributors.</sub>
</p>
