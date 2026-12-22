<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Hardware

TST Swap Miner runs on NVIDIA GPUs under Windows x64 and Linux x86_64. It lists only what has been tested on physical hardware as supported,
and it reports what it detects without claiming more.

## What is supported

| GPU | Windows x64 | Linux x86_64 |
|---|---|---|
| **GeForce RTX 3080, 12 GB** | **Qualified** | **Qualified** |
| Other GeForce RTX 30, 40 and 50 cards | Built for; not yet verified on hardware | Standalone solver benchmarks passed on several models ([results](BENCHMARKS.md)); live mining not yet verified |
| AMD and other vendors | Not supported | Not supported |
| Several GPUs in one machine | Not supported for mining | Not supported for mining |

On Windows, the setup wizard and MicroPool mining have also been played through natively on the reference RTX 3080. That was a playtest, not a new qualification.

**Qualified** means the exact card, operating system and driver family were tested: correct proofs against an independent CPU check,
accepted pool shares and a ten-minute live session. The results are summarized in [Benchmarks](BENCHMARKS.md); the raw receipts are kept outside this repository.
**Built for** means the package contains code for that architecture and nothing more. It has not been tested yet, so it is not promised.

## Memory

The miner chooses a memory layout from the GPU memory that is actually free when it starts:

| Layout | Free GPU memory needed |
|---|---|
| 12G | about 9 GiB |
| 8G | about 7 GiB |

Your desktop, a browser or other programs reduce free memory, and so does Windows. The miner keeps 512 MiB in reserve. A card's total size is not what counts.
The 8G layout passed a constrained-memory test on a 12 GB card; no physical 8 GB card has been qualified.

## Drivers and operating systems

- An official NVIDIA driver, **R580 series or newer**. You do not need the CUDA toolkit.
- Windows x64, or Linux x86_64 with glibc 2.35 or newer.
- The console shows whether your driver is *compatible*. Compatible means the driver can run the miner. It is separate from *qualified*, so a yellow
  "Physical: not established" line in the startup checklist means your exact card and driver pairing has not been tested yet. Mining still works.

## Check your system

```sh
./tst-swap-miner --list-devices     # GPU, free memory, which layout fits. Read-only; never starts mining.
./tst-swap-miner --diagnostics      # A redacted local report you can share when asking for help.
```

## More detail

- [Compatibility notes](COMPATIBILITY.md): the qualification record and the rules for adding a card.
- [Driver compatibility](DRIVER-COMPATIBILITY.md) and [hardware admission](HARDWARE-ADMISSION.md): how drivers and memory are checked.
- Multi-GPU supervision exists in the code, but physical multi-GPU qualification is pending and it is not offered as a supported way to mine.
