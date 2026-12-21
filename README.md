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
  Permanently zero developer fee. No account. Nothing runs in the cloud.
</p>

<p align="center">
  <a href="#download"><strong>Download</strong></a> &nbsp;·&nbsp;
  <a href="#quick-start">Quick start</a> &nbsp;·&nbsp;
  <a href="#performance">Performance</a> &nbsp;·&nbsp;
  <a href="#hardware">Hardware</a> &nbsp;·&nbsp;
  <a href="docs/README.md">Documentation</a> &nbsp;·&nbsp;
  <a href="https://github.com/TheSummerTriangle/tst-swap-micropool">TST Swap MicroPool</a>
</p>

<p align="center">
  <strong>Mining solo?</strong> Pair it with <a href="https://github.com/TheSummerTriangle/tst-swap-micropool">TST Swap MicroPool</a>,<br>
  the companion personal pool for your own Swap node, from the same project. <a href="#tst-swap-micropool">More below</a>.
</p>

## Download

**TST Swap Miner 2.3.0-early-access — Early Access**

- **[Download for Linux](https://github.com/TheSummerTriangle/tst-swap-miner/releases/download/v2.3.0-early-access/tst-swap-miner-linux-x86_64.tar.zst)**: x86_64, glibc 2.35 or newer<br>
  `tst-swap-miner-linux-x86_64.tar.zst`
- **[Download for Windows](https://github.com/TheSummerTriangle/tst-swap-miner/releases/download/v2.3.0-early-access/tst-swap-miner-win64.zip)**: Windows x64<br>
  `tst-swap-miner-win64.zip`

Both need an NVIDIA GPU and an official NVIDIA driver, R580 series or newer. You do not need the CUDA toolkit.
Each package comes with a checksum; [verify it](docs/INSTALLATION.md#verify-the-download) before you run anything.
Checksums and provenance are on the [release page](https://github.com/TheSummerTriangle/tst-swap-miner/releases/tag/v2.3.0-early-access):
[SHA256SUMS](https://github.com/TheSummerTriangle/tst-swap-miner/releases/download/v2.3.0-early-access/SHA256SUMS),
[provenance ZIP](https://github.com/TheSummerTriangle/tst-swap-miner/releases/download/v2.3.0-early-access/tst-swap-miner-provenance.zip) and the
[corresponding source](https://github.com/TheSummerTriangle/tst-swap-miner/releases/download/v2.3.0-early-access/tst-miner-corresponding-source.tar.zst).
The provenance ZIP contains the build receipt, source manifest, verification reports and qualification disclosures.

> [!NOTE]
> **The first Early Access release is published.** TST Swap Miner 2.3.0-early-access is an unsigned preview.
> Qualification so far means ten-minute live sessions on one RTX 3080 12 GB; long-duration endurance runs have
> not been completed. The performance and hardware sections are limited to what has been measured.

## Quick start

Extract the package, open a terminal in its folder, and run setup. Enter your [MicroPool](#tst-swap-micropool) address and your public wallet address, then choose **Save and start mining**.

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

Setup is two screens, and mining never starts until you choose it. Step by step: [Quick start](docs/QUICK-START.md).

## The Mocha console

<p align="center">
  <img src="docs/assets/showcase/console.png" alt="The TST Swap Miner console in a terminal: a startup checklist with profile, engine, GPU, driver, Guardian and pool; a live GPU line; and the GPU panel showing temperatures, power, clocks and protection limits, in Catppuccin Mocha colors." width="86%">
</p>

<p align="center">
  <sub>Rendered by the final miner console code from fixture telemetry for a single RTX 3080. No GPU, pool or wallet was involved,<br>
  and the numbers are not a measurement. Captures from physical runs are described in <a href="docs/PROVENANCE.md">provenance</a>.</sub>
</p>

Mining shows a startup checklist, then one readable line per update. Press a key for more, without leaving the terminal:
`H` performance, `G` GPU, `E` energy, `S` shares, `N` network, `P` pause, `R` resume, `Q` quit.
Every temperature, power and efficiency value shows where it came from, and missing sensors say so instead of showing zero.
See the [console guide](docs/CONSOLE.md).

## Why TST Swap Miner

- **Zero developer fee, permanently.** There is no fee mining, now or later. The console states `dev fee 0%` at every start.
- **Two-screen setup.** A pool, a public wallet address, and you are mining in the same terminal.
- **Thermal protection you can see.** [Guardian](docs/THERMAL-PROTECTION.md) is offered when your GPU's sensors are readable.
  It pauses or stops mining at limits shown during setup. It never changes clocks, voltage, fans or power limits.
- **Checked work.** Proofs found on the GPU are verified again on the CPU.
- **Standalone.** No CUDA toolkit, node or account. The miner contacts only the pool you choose, and optional downloads ask first.
- **Private by default.** Local monitoring is opt-in and listens on your own machine only. You only ever enter a public wallet address.
- **Open source.** GPL-3.0-or-later, with pinned public build inputs and the corresponding source published with every package.

## Performance

<!-- BENCH-README:START -->
<p align="center">
  <img src="docs/assets/benchmarks/throughput.svg" alt="Horizontal bar chart of completed graphs per second by GPU: RTX 5090 32 GB 35.87; RTX 5080 16 GB 19.95; RTX 3090 Ti 24 GB 17.18 (partial); RTX 3090 24 GB 15.99; RTX 4070 12 GB 11.15; RTX 3070 8 GB 9.34; RTX 5060 Ti 16 GB 9.29; RTX 3060 Ti 8 GB 8.31; RTX A4000 16 GB 8.24. RTX 5060 8 GB has no measurement." width="640">
</p>
<!-- BENCH-README:END -->

Nine GPUs measured, in completed Cuckaroo29s graphs per second (the tenth, an RTX 5060 8 GB, was not admitted). Each card ran the Linux release package for about ten minutes at stock settings, and every graph was checked against a golden reference. Hatched bars are partial or preliminary.
Energy efficiency, steady rates, the status of each card and the method: **[Benchmarks](docs/BENCHMARKS.md)**.

**Live mining on an RTX 3080 12 GB** is a different measurement and is kept separate: ten minutes to the original [MicroPool](docs/MICROPOOL.md#two-micropools), with the original qualified release packages.

| Package | Graph rate | Accepted / rejected | Duration |
|---|---:|---:|---:|
| Windows x64 (final coin-layer build) | 15.52 g/s | 282 / 0 | 600 s |
| Linux x86_64 | 15.44 g/s | 145 / 0 | 600 s |

`g/s` is completed graphs per second, counting current-job work only. Drivers: 621.01 for Windows, 620.70.10 for Linux. The Linux session averaged 342 W of board power.
These are separate sessions, not a head-to-head comparison, and **TST makes no comparison with other miners**.

The numbers describe the original release packages; earlier results are kept in the [benchmark documentation](docs/BENCHMARKS.md#retained-release-results). The newest setup and console work has not had a full benchmark campaign.
Sources and method: [development status](docs/DEVELOPMENT-STATUS.md#hardware-and-performance), [benchmark methodology](docs/BENCHMARKS.md#measurement-protocol).

## Hardware

| GPU | Windows x64 | Linux x86_64 |
|---|---|---|
| **GeForce RTX 3080, 12 GB** | Qualified | Qualified |
| Other GeForce RTX 30, 40 and 50 cards | Built for; not yet verified on hardware | Standalone solver benchmarks passed on several models ([results](docs/BENCHMARKS.md)); live mining not yet verified |
| AMD and other vendors, mixed-vendor and multi-GPU rigs | Not supported | Not supported |

Detecting a card is not a support claim; the miner reports what it finds and no more.
On Windows, the setup wizard and MicroPool mining have been played through natively on the reference RTX 3080. That was a playtest, not a new qualification.
Memory needs, drivers and how a card is admitted: [Hardware guide](docs/HARDWARE.md).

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

[TST Swap MicroPool](https://github.com/TheSummerTriangle/tst-swap-micropool) is the companion personal pool for this miner:
native C++ for Linux and Windows, zero developer fee, a durable block ledger and the same Mocha console. It takes work from your own Swap node,
so you mine solo with no public pool in between.

> **Early Access.** Version 0.1.0 is an unsigned preview and not yet production-ready. It can mine mainnet and submit the blocks you find
> to your own node, both as explicit opt-ins. Its mining protocol is plain TCP: keep it on a network you control.

Start with its [README](https://github.com/TheSummerTriangle/tst-swap-micropool#download) and the
[mainnet deployment guide](https://github.com/TheSummerTriangle/tst-swap-micropool/blob/main/docs/MAINNET-DEPLOYMENT.md).
How the two connect: [MicroPool guide](docs/MICROPOOL.md).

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
