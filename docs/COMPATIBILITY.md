# Hardware and platform compatibility

Windows x64 and Linux x86_64 NVIDIA pool releases exist for the tested RTX 3080 12 GB configuration. Both 8G and 12G layouts passed 10,000-graph parity and independent proof verification in the retained receipts; see [README](../README.md) and [LINUX-BUILD](../research/x10.17-relay/LINUX-BUILD.md). RTX 40/50 builds exist, but community verification is pending.

AMD, mixed-vendor and unlisted NVIDIA architectures are **not supported**
as release-qualified targets. The rows below are targets; a build or a detection
result is not support. Linux N-device Constellation C3 orchestration is now
implemented in source (one pool connection, C1/C2 ownership, real worker IPC,
per-GPU Guardian and Observatory/Mocha telemetry), but **physical multi-GPU
qualification is pending**; do not claim production multi-GPU support from
independently launched direct solvers, CPU tests or mock workers. Native Windows Constellation C4 process/IPC and single-GPU validation are complete;
physical Windows multi-GPU qualification remains pending and is not claimed. See
[CONSTELLATION-C3.md](CONSTELLATION-C3.md) and [CONSTELLATION-C4.md](CONSTELLATION-C4.md).

| Target hardware | Memory supplied by project owner | Intended first backend | Priority | TST validation |
| --- | --- | --- | --- | --- |
| NVIDIA RTX 3080 (Ampere) | 12 GB | CUDA | Initial | Windows and Linux releases; 10,000-graph parity and live pool tested. |
| AMD Vega Frontier Edition (Vega/GCN) | 16 GB | OpenCL | Initial | Not tested |
| AMD Vega 64 (Vega/GCN) | 8 GB | OpenCL | Next | Not tested |
| AMD RX 580 (GCN) | Capacity not specified; confirm exact card | OpenCL | Next | Not tested |
| NVIDIA Turing, Ada, Blackwell and future architectures | Model-dependent | CUDA, subject to compiler/driver availability | Extensibility target | Not tested |
| AMD RDNA and future architectures | Model-dependent | OpenCL first; Vulkan candidate | Extensibility target | Not tested |

Windows and Linux are both product targets. The tested release is the RTX 3080 12 GB configuration; other entries require their own qualification. Windows GPU memory budgets and display use can reduce available VRAM; installed capacity alone does not establish viability. The shared host admission policy reserves 512 MiB and requires 9216 MiB usable VRAM for the 12G layout or 7168 MiB usable for the 8G layout (`docs/HARDWARE-ADMISSION.md`). Synthetic capacity-class tests are policy tests, not physical qualification; a synthetic 10 GB result does not qualify a physical 10 GB model. Historical upstream claims of 4–6 GB operation apply to those miners and versions, not to TST Swap Miner. Do not recommend unsupported legacy operating systems just to meet an old miner's memory threshold.



## NVIDIA driver compatibility (D1-R2)

Native packaged cubins for `sm_86`, `sm_89` and `sm_120` are admissible on
official NVIDIA R580+ / CUDA 13.x drivers with a well-formed measured driver API
of 13000 or newer; the driver does not have to match the CUDA 13.5 toolkit
minor version. PTX fallback for other compute capability >= 8.6 targets requires
API 13050 or newer. Pre-R580 drivers, unmeasured drivers and malformed API
reporting are rejected. Compatible execution (`Eligible`) is distinct from
physical qualification (`pending` / not physically qualified unless the exact
GPU/OS/driver-release pairing is receipted); API 13050 is the release baseline
only and does not automatically claim physical qualification. See
[DRIVER-COMPATIBILITY.md](DRIVER-COMPATIBILITY.md).

## Qualification record required for support

Each future verified row must identify exact GPU model/revision, usable VRAM,
OS/kernel, driver/runtime, backend, toolkit/compiler, TST revision and workload
configuration. It needs correct proofs against the CPU oracle, accepted protocol
fixtures, observed allocation high-water mark, cancellation/fault handling,
telemetry availability and a linked stability/benchmark receipt.

Mark capabilities independently: enumerated, solver-correct, pool-tested,
solo-tested, telemetry-tested and stability-tested. Detection or a kernel compile
is not mining support. Missing board-power or temperature sensors remain explicit;
never present missing values as zero.

Multiple identical GPUs, multiple different GPUs and mixed NVIDIA/AMD rigs require
separate tests. Deduplicate devices across APIs by stable identity; do not schedule
the same physical GPU twice. Record aggregate and per-device behavior, CPU load,
nonce uniqueness and isolation when a worker fails.

Kernel capability checks must cover usable allocation sizes, workgroup/local
memory limits, integer operations and the atomics actually used. Query the
OpenCL extensions or Vulkan features on each OS/driver; do not infer them solely
from GPU marketing names. Unsupported capabilities should produce an explanation
and a safe disabled device, not a crash or an unverified fallback.


## Production usability qualification (2026-12-14)

Configuration parsing/validation, preferences, interactive keyboard controls,
supervisor/Guardian pause-resume, simulated multi-device console rendering,
narrow-terminal formatting and optional persistent statistics are CPU-tested on
Linux. Native Windows console input/rendering, live pool/micropool operation,
physical Guardian sensors and actual multi-GPU orchestration remain unqualified.
The console's N-device display originated as a simulated Observatory snapshot
capability. C3 now wires Linux multi-GPU selection into the production
Constellation supervisor path (physical multi-GPU qualification remains
pending); non-SCH1 engines (Supernova, G1b, AMD native, CPU native) and
automatic tuning remain unavailable and configuration rejects attempts to
enable them, including the CPU-only tuner without a qualified provider/entry
point. Native Windows Constellation multi-device execution is implemented and
process-qualified in C4; physical Windows multi-GPU qualification remains
pending and is not advertised as complete support. Mocha 2.2 adds redesigned interactive panels and quiet notification
defaults; see MOCHA-2.2.md. The standalone runtime and dependency
audit is in [STANDALONE.md](STANDALONE.md).


## Observatory 2.0 qualification (2026-12-14)

The embedded dashboard, read-only HTTP API, bounded historical telemetry,
electricity cost calculation, optional read-only Swap node JSON-RPC monitor,
node disconnect/recovery, block candidate/confirmation semantics and
`tst-miner-coordinator-v1` contract are CPU-tested on Linux with synthetic
loopback pools/nodes and simulated 1/2/4/8-device snapshots. Live GPU overhead,
live MicroPool/Swap node integration, live coordinator consumption, native
Windows sockets/process behavior and actual multi-GPU mining remain unqualified.
Observatory and node monitoring stay disabled by default, loopback-only and
read-only. See [OBSERVATORY-2.md](OBSERVATORY-2.md).
