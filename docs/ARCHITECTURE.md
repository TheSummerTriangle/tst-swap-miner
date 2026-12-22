# Architecture

Status: living document. The original Phase 0 module-boundary proposal (2026-12-03) is retained below for lineage, but it is no longer the current implementation state.

Current implementation (2026-12-14):

| Area | State |
| --- | --- |
| C++20 engine, CPU verifier, CPU reference solver | Implemented and CPU-tested |
| CUDA generation/trimming/recovery backend | Implemented; single-GPU Windows/Linux NVIDIA pool releases qualified for the tested RTX 3080 12 GB configuration (PRs #21/#27/#28) |
| Pool client, failover, watchdog, continuous live pool mode | Implemented; continuous mode is CPU-tested, not live-qualified |
| Human console, Guardian, Observatory v1 | Implemented on the production handoff branch; CPU-tested, not live/Windows-qualified |
| Mocha Console 2.0, JSON profiles/configuration, keyboard controls, persistent statistics | Implemented on the campaign branch; CPU/PTY-tested, not live/Windows-qualified; multi-device display simulated only |
| Engine Registry / non-SCH1 engines / autotuning | Extension points and validation only; not implemented; configuration rejects unavailable selections |
| AMD OpenCL | Backend skeleton/research only; not qualified |
| Multi-GPU | Linux Constellation C3 and native Windows C4 production paths implemented: one pool connection, C1/C2 ownership supervisor, real worker IPC, per-GPU Guardian and per-device Observatory/Mocha; native Windows process/IPC and physical single-GPU validation complete; physical multi-GPU qualification pending |
| GUI, node manager, personal pool | Planned; not implemented |

The module boundaries below remain the design direction. They do not establish support for an unimplemented module. [Source evidence and license gates](UPSTREAM.md) govern all reuse decisions.


## Modules and boundaries

```mermaid
flowchart TD
    GUI[Optional desktop wizard] --> Control[Local control interface]
    CLI[Headless CLI] --> Core[C++ engine and scheduler]
    Control --> Core
    Core --> Verify[CPU proof and target verifier]
    Core --> CUDA[CUDA worker]
    Core --> OpenCL[OpenCL worker]
    Core -. future .-> Vulkan[Vulkan candidate]
    Core --> Jobs[Job source adapters]
    Jobs --> Public[Public pool]
    Jobs --> Solo[Direct local solo RPC]
    Jobs --> Personal[Personal pool service]
    Solo --> Node[Official local Swap node]
    Personal --> Node
    Manager[Node manager] --> Node
    GUI --> Manager
    GUI --> Wallet[External official wallet / public address]
```

| Module | Responsibility | Excluded dependencies |
| --- | --- | --- |
| `core` | Immutable jobs, nonce allocation, worker lifecycle, cancellation, solution routing and statistics | GUI, wallet keys, node process management |
| `consensus` | Exact Cuckaroo29s verification, packing/hash/target arithmetic, address and block encoding helpers where admitted | GPU SDKs, network connections |
| `backends` | Device enumeration/capabilities, memory plan, graph generation/trimming, cycle recovery and worker statistics | Pool dialects, payouts, GUI |
| `protocol` | Pool dialect adapters, TLS, local node RPC job source and synthetic replay source | GPU kernels, wallet signing |
| `telemetry` | Read-only temperature/power/memory/throughput sampling and quality flags | Remote collection, automatic hardware writes |
| `cli` | Explicit user commands, profiles, configuration and machine-readable output | GUI/runtime requirement |
| `node-manager` | Optional official download/install, process and data-directory ownership, sync/status/upgrade handling | Mining start, arbitrary system service or firewall changes |
| `personal-pool` | Jobs for local/LAN workers, unique nonce partitions, CPU share validation and block submission to local node | Wallet spending, Redis accounting, mandatory external services |
| `desktop` | Optional setup wizard and monitoring over local interfaces | Kernel implementation, embedded wallet custody |

Initially link backend modules explicitly and keep SDK dependencies optional.
Define a versioned narrow C ABI only when dynamic plugins are needed; do not
freeze a public C++ ABI across toolchains. Each backend must support enumeration,
capability reporting, memory estimates, work execution, cancellation and cleanup.
A bounded worker per GPU owns its context. The scheduler allocates independent
nonce ranges and deduplicates physical devices by stable identity across APIs.
The CGM-001 multi-GPU recommendation is one supervisor plus one qualified worker
process per GPU, selected by stable UUID, with per-device fault isolation and
explicit nonce ownership; see TST research issue #181. The current ship
executable remains single-device. Per-device subprocess isolation is the CGM-001
v1 recommendation, not a claim that the current binary already supports N GPUs.

`Job` records carry an opaque source/job ID, local generation number, exact
`pre_pow` bytes, immutable algorithm parameters, target/difficulty and allocated
nonce domain. `Solution` records carry that identity, nonce and 32 sorted edges.
Host verification precedes submission. Never trust a GPU-found cycle or a pool's
algorithm name without parameter validation. Bounded queues and cancellation at
kernel boundaries limit job-switching delay; late solutions are classified with
their original job and adapter policy rather than silently reassigned.

## Backend decision

| Candidate | Concrete evidence | Phase 0 recommendation |
| --- | --- | --- |
| CUDA / NVIDIA | Native Tromp CUDA and Swap-reference CUDA sources already implement generation, bucket trimming and recovery. CUDA exposes device allocation, streams/events and architecture-specific compilation | First NVIDIA backend. Start with Ampere; independently validate every admitted solver and toolkit/driver combination |
| OpenCL / AMD | Swap-reference and grin-miner OpenCL kernels exist. The reference kernel uses 64-bit integer operations/atomics, local memory and barriers, giving a direct Vega/the reference host porting path | First AMD backend. Query actual extensions, workgroup/allocation limits and runtime behavior on each OS; no assumption that an installed driver supplies usable OpenCL |
| Vulkan / AMD or cross-vendor | No C29s solver found in bounded research. Compute and feature discovery exist, but algorithm porting, barriers, memory management and subgroup behavior would require new validation | Keep an optional backend boundary. Prototype only after CPU/CUDA/OpenCL correctness baselines; promote only if correctness, compatibility or measured efficiency justifies it |

This choice reduces porting uncertainty; it does **not** establish CUDA speed
superiority or OpenCL superiority on Vega. No backend comparison has run.
Tromp's current Makefile still contains historical architecture flags, while
GGM3 changes PoW semantics. Neither should be compiled unchanged as the TST
Ampere/Swap engine. Build explicit GPU targets with compatible toolkit versions,
retain portable kernel variants and admit only reviewed source, not old PTX.

For OpenCL, [the Khronos C specification](https://registry.khronos.org/OpenCL/specs/unified/html/OpenCL_C.html)
describes optional 64-bit atomic extensions; the
[reference kernel](https://github.com/swap-dev/SwapReferenceMiner/blob/bb215d694d45a4312e5420b2acae0c020429f8d7/src/OclSolver/kernel.cl)
actually declares and uses them. For Vulkan, integer shader support, buffer and
shared 64-bit atomics are separate feature checks; see
[Khronos atomic feature documentation](https://docs.vulkan.org/refpages/latest/refpages/source/VkPhysicalDeviceShaderAtomicInt64Features.html).
A port might change which atomics are required, but that is a new algorithmic
implementation to verify, not a reason to skip capability checks.
[NVIDIA's compiler documentation](https://docs.nvidia.com/cuda/cuda-compiler-driver-nvcc/)
distinguishes virtual and real architecture targets. Driver/toolkit availability
and kernel correctness must gate any future Turing/Ada/Blackwell claims.

Use graph trimming and CPU cycle finding as an initial functional split where
admitted sources support it. Measure CPU bottlenecks and recovery cost before
moving more work to GPU. Keep backend-specific bucket sizing, occupancy and
memory tradeoffs separate from consensus. Overflow, discarded edges and graph
aborts must be observable; silently dropping work cannot inflate performance.

## Mining modes and local independence

**Public pool:** the engine's adapter obtains jobs and submits shares to the
user-selected endpoint. Public pools may impose their own payout rules or fees;
TST adds no fee work or hidden fallback destinations. Losing all configured
sources stops useful mining rather than switching to a developer account.

**Direct solo:** a node RPC adapter requests a template paying the user's public
address, allocates nonce8/search nonces, and submits a qualifying full block to
the local daemon. The official daemon handles consensus, peers and propagation.
There is no wallet RPC dependency. Direct solo can share the same template codec
and verifier library with the personal pool.

**Personal LAN pool:** a separately managed headless service connects to the
local daemon and supplies jobs to multiple worker engines. All rewards go
directly to one configured public receiving address. Worker shares measure work;
they do not create custodial balances or automatic transfers. It works on
localhost first; LAN mode needs explicit binding/access configuration. Pool
protocol access may be LAN-facing while management and node RPC stay loopback.
Avoid broadcasting tokens or sending worker access credentials in public logs.

The existing Electron micropool's small TCP/RPC service is the preferred
modernization candidate, subject to the licensing gate. Extract the service,
replace its generated verifier with the shared native one and add bounded
messages, exact arithmetic and job records. A maintained Node runtime with a
small native helper is an acceptable first service packaging choice if licenses
are cleared; the engine does not need Node. If permissions remain unclear, a
small independent C++ service can use the same documented protocol. The large
Redis/wallet-payout pool is outside this noncustodial design.

Once installed, neither local mode contacts a vendor API, hosted wallet,
external Stratum service, account server or license server. The node still
requires ordinary internet-connected blockchain peers to follow mainnet.
Disconnects must expose sync state and pause stale work, not claim autonomous
mainnet operation on an isolated chain.

## Node and wallet lifecycle

Node management is optional: use an existing compatible local daemon or an
explicitly selected managed installation. Install only official, pinned,
platform-specific releases with publisher/integrity verification, safe extraction,
disk-space checks and clear status. Do not auto-execute arbitrary downloaded
scripts. Keep binaries and blockchain data outside the source tree. Report sync
height, peer connectivity, readiness, disk use and errors; sync alone never
starts mining. Cancellation and upgrades must preserve data and receiving-address
configuration. The manager owns only processes/data it created, and must not
stop unrelated node instances. Do not silently enable remote RPC, UPnP or host
service autostart.

The wizard can open an external official wallet or its official download page,
then accept/validate a public receiving address and network. It does not create,
import, scan or unlock wallets. Initially accept standard mining addresses;
subaddress mining is rejected by the reviewed daemon. Explain how to obtain a
compatible receiving address without asking for secrets.

## Control, setup and monitoring

Prefer an optional Qt-based native desktop wizard once the headless interfaces
stabilize; exact Qt version/modules and license obligations are a later admission
decision. Setup order: read-only discovery, public address and mode selection,
node choice/sync if needed, profile preview, and explicit **Start mining**.
CLI uses the same configuration and core; merely opening a status command must
not load a solver or start mining.

Use local pipes/Unix sockets for control where practical, or authenticated
loopback HTTP with bounded requests. No control endpoint is anonymously exposed
to the LAN. Version configuration schemas and reject unsafe unknown settings.
Logs stay local; exports are user initiated and redact secrets/identities.

Telemetry adapters may use user-installed NVIDIA management APIs, Linux AMD
interfaces or admitted Windows AMD APIs. Read sensors by stable device and label;
record board versus chip power, sensor age, unsupported fields and confidence.
Display GPU temperature, board watts, allocated/available VRAM, GPS and graphs/J
with the measurement boundary visible. Never substitute a power limit for
measured power or report unsupported sensors as zero.

Profiles optimize measured objectives: Efficiency for graphs/J, Balanced for an
explicit throughput/energy compromise, and Maximum Performance for GPS within
user limits. Initial autotuning changes only safe solver parameters after an
explicit mining/benchmark start. Clock/power/fan controls require separate
consent, capability checks, bounded limits and restoration of prior settings.
No profile overrides thermal protections or applies unvalidated settings from
another architecture. Durable safety limits and device faults override all
profiles; no unbounded restart/reset loop is permitted.

## Implementation gates

First implement the offline CPU verifier/fixture harness in [the roadmap](archive/ROADMAP.md).
Then admit an initial solver and minimal job adapter, measure actual VRAM and
correctness, and qualify hardware one combination at a time. Protocol fixtures,
source notices and safety behavior must exist before live mining. GUI, pool
modernization, node downloads and performance tuning remain later scoped tasks.
