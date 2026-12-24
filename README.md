<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<p align="center">
  <img src="docs/assets/showcase/banner.svg" alt="TST Swap Miner. The geometric TST mark beside the product name." width="560">
</p>

<p align="center">
  <strong>Open-source Swap (XWP) mining for NVIDIA GPUs.</strong><br>
  Zero developer fee. No account. Nothing runs in the cloud.<br>
  Mining solo? Pair it with <a href="https://github.com/TheSummerTriangle/tst-swap-micropool">TST Swap MicroPool</a>, your own personal pool.
</p>

<p align="center">
  <a href="#performance">Performance</a> &nbsp;·&nbsp;
  <a href="#hardware">Hardware</a> &nbsp;·&nbsp;
  <a href="docs/README.md">Documentation</a>
</p>

## Download

**Early Access 2.3.0 — Revision 4.** Needs an NVIDIA GPU and an official driver, R580 or newer. No CUDA toolkit.

- **[Download for Linux](https://github.com/TheSummerTriangle/tst-swap-miner/releases/download/v2.3.0-early-access-r4/tst-swap-miner-linux-x86_64.tar.zst)**: x86_64, glibc 2.35 or newer
- **[Download for Windows](https://github.com/TheSummerTriangle/tst-swap-miner/releases/download/v2.3.0-early-access-r4/tst-swap-miner-win64.zip)**: Windows x64

[Checksums](https://github.com/TheSummerTriangle/tst-swap-miner/releases/download/v2.3.0-early-access-r4/SHA256SUMS) ([how to verify](docs/INSTALLATION.md#verify-the-download)) ·
[Provenance ZIP](https://github.com/TheSummerTriangle/tst-swap-miner/releases/download/v2.3.0-early-access-r4/tst-swap-miner-provenance.zip) ·
[Corresponding source](https://github.com/TheSummerTriangle/tst-swap-miner/releases/download/v2.3.0-early-access-r4/tst-miner-corresponding-source.tar.zst) ·
[Release page](https://github.com/TheSummerTriangle/tst-swap-miner/releases/tag/v2.3.0-early-access-r4)

> [!IMPORTANT]
> This Early Access release is published unsigned. Revision 4 adds the unified Mocha dashboard and console presentation with its audit-remediation fixes, retaining Revision 3's epoch-telemetry hardening, stale-job-generation rejection, qualified VRAM authority reporting, bounded solver recovery and automatic VRAM protection. A 5-cycle live smoke ran on the UI-001 candidate with one RTX 3080 12 GB; long-duration qualification of the final binaries, restart/failure drills and other cards remain open. See the [release notes](docs/RELEASE-NOTES-2.3.md).

## Quick start

Extract the package, open a terminal in its folder and run setup. Enter your [MicroPool](#tst-swap-micropool) address and a login, then choose **Save and start mining**.

> **No pool yet?** The miner needs a pool to mine to. To mine solo, run TST Swap MicroPool, which in turn needs **your own synchronized Swap node** and about 49 GB of SSD space for its blockchain.
> Start with [Set up your Swap node](https://github.com/TheSummerTriangle/tst-swap-micropool/blob/main/docs/NODE-SETUP.md).

**Linux**

```sh
./tst-swap-miner --setup
# next time, start your saved profile:
./tst-swap-miner --run --profile default \
  --config ~/.config/tst-swap-miner/config.json
```

**Windows (PowerShell)**

```powershell
.\tst-swap-miner.exe --setup
# next time, start your saved profile:
.\tst-swap-miner.exe --run --profile default `
  --config "$env:APPDATA\tst-swap-miner\config.json"
```

Full walkthrough: [Quick start guide](docs/QUICK-START.md).

## The Mocha console

<p align="center">
  <img src="docs/assets/showcase/console.png" alt="The TST Swap Miner console in a terminal: a startup checklist with profile, engine, GPU, driver, Guardian and pool; a live GPU line; and the GPU panel showing temperatures, power, clocks and protection limits, in Catppuccin Mocha colors." width="86%">
</p>

<p align="center">
  <sub>Rendered from fixture data. No GPU, pool or wallet was involved, and the numbers are not a measurement.</sub>
</p>

Press `H` performance, `G` GPU, `E` energy, `S` shares, `N` network, `P` pause, `R` resume or `Q` quit at any time.
Sensors that are missing say so instead of showing zero. More in the [console guide](docs/CONSOLE.md).

## Why TST Swap Miner

- **Zero developer fee, permanently.** The console says `dev fee 0%` at every start.
- **Visible thermal protection.** [Guardian](docs/THERMAL-PROTECTION.md) pauses or stops mining at limits you see during setup. It never touches clocks, voltage, fans or power limits.
- **Checked work.** Every proof found on the GPU is verified again on the CPU.
- **Standalone and private.** No CUDA toolkit, node or account. It contacts only your pool, and you only ever enter a public address.
- **Open source.** GPL-3.0-or-later, with the corresponding source published with every package.

## Performance

<!-- BENCH-README:START -->
<p align="center">
  <img src="docs/assets/benchmarks/throughput.svg" alt="Horizontal bar chart of completed graphs per second by GPU: RTX 5090 32 GB 35.87; RTX 5080 16 GB 19.95; RTX 3090 Ti 24 GB 17.18 (partial); RTX 3090 24 GB 15.99; RTX 4070 12 GB 11.15; RTX 3070 8 GB 9.34; RTX 5060 Ti 16 GB 9.29; RTX 3060 Ti 8 GB 8.31; RTX A4000 16 GB 8.24; RTX 3060 12 GB 5.97 (partial). RTX 5060 8 GB has no measurement." width="640">
</p>
<!-- BENCH-README:END -->

Ten GPUs at stock settings, every graph checked against a golden reference. Nine ran for about ten minutes; the RTX 3060 12 GB was capped at five minutes and is partial. Hatched bars are partial. Efficiency and method: **[Benchmarks](docs/BENCHMARKS.md)**.

**Live mining on an RTX 3080 12 GB** is measured separately: ten minutes to a [MicroPool](docs/MICROPOOL.md#two-micropools).

| Package | Graph rate | Accepted / rejected | Duration |
|---|---:|---:|---:|
| Windows x64 | 15.52 g/s | 282 / 0 | 600 s |
| Linux x86_64 | 15.44 g/s | 145 / 0 | 600 s |

`g/s` is completed graphs per second, counting current-job work only (drivers 621.01 Windows, 620.70.10 Linux; Linux averaged 342 W).
These are separate sessions, not a head-to-head, and **TST makes no comparison with other miners**. They describe the original release packages; the newest setup and console work has not had a full benchmark campaign.
Method: [live mining results](docs/BENCHMARKS.md#live-mining-results), [benchmark methodology](docs/BENCHMARKS.md#measurement-protocol).

## Hardware

| GPU | Windows x64 | Linux x86_64 |
|---|---|---|
| **GeForce RTX 3080, 12 GB** | Qualified | Qualified |
| Other GeForce RTX 30, 40 and 50 cards | Built for; not yet verified on hardware | Standalone solver benchmarks passed on several models ([results](docs/BENCHMARKS.md)); live mining not yet verified |
| AMD and other vendors, mixed-vendor and multi-GPU rigs | Not supported | Not supported |

Detecting a card is not a support claim. On Windows, setup and MicroPool mining have been played through natively on the reference RTX 3080, a playtest rather than a new qualification.
Memory, drivers and admission: [Hardware guide](docs/HARDWARE.md).

## TST Swap MicroPool

The companion personal pool: native C++ for Linux and Windows, zero developer fee, a durable block ledger and the same Mocha console.
It takes work from your own Swap node, so you mine solo with no public pool in between. The node must be running and fully synchronized first. Early Access, and its protocol is plain TCP: keep it on a network you control.

[Download MicroPool](https://github.com/TheSummerTriangle/tst-swap-micropool#download) · [Set up your Swap node](https://github.com/TheSummerTriangle/tst-swap-micropool/blob/main/docs/NODE-SETUP.md) · [Mainnet deployment guide](https://github.com/TheSummerTriangle/tst-swap-micropool/blob/main/docs/MAINNET-DEPLOYMENT.md) · [How the two connect](docs/MICROPOOL.md)

## Documentation

[Installation](docs/INSTALLATION.md) · [Quick start](docs/QUICK-START.md) · [Configuration](docs/CONFIGURATION.md) · [Hardware](docs/HARDWARE.md) ·
[Thermal protection](docs/THERMAL-PROTECTION.md) · [Troubleshooting](docs/TROUBLESHOOTING.md) · [MicroPool](docs/MICROPOOL.md) · [**All documentation**](docs/README.md)

## Support

Questions and bug reports: [open an issue](https://github.com/TheSummerTriangle/tst-swap-miner/issues), with the output of `tst-swap-miner --diagnostics` (a local report that redacts credentials and never starts mining).

TST Swap Miner is free, with a permanent zero developer fee. Voluntary donations support development and hardware testing. Swap (XWP) address:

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
