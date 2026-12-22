# TST Miner roadmap (archived)

> **Archived.** This is the original phase plan from the start of the project. It is not a current schedule, and several phases are complete. For what is implemented today see the [documentation index](../README.md) and the [release notes](../RELEASE-NOTES-2.3.md).

These milestones are implementation proposals, not standing authorization to run
mining, change GPU settings or alter existing deployments. Correctness precedes
speed; every release remains free with zero developer fees.

| Milestone | Deliverable and acceptance gate | Status |
| --- | --- | --- |
| Phase 0 — foundation | Independent public repository; pinned upstream research; license risks; modular design; measurement plan and honest support matrix | Complete |
| Phase 1 — correctness foundation | CMake/C++20 CPU-only library and CLI verifier; deterministic public positive/negative fixtures; exact Cuckaroo29s hashing, target and nonce semantics; bounded mock pool and node replay | Proposed next |
| Phase 2 — minimal headless miner | Audited reference solver integration, CUDA Ampere and OpenCL Vega paths; explicit start; CPU verification of all proofs; one GPU per run; memory/error/cancellation handling; public-pool dialect tests | Planned |
| Phase 3 — local autonomy | Official local node manager; direct solo mining; modernized micropool service if licensing permits; one receiving address, loopback defaults, optional authenticated LAN workers; no custodial payouts | Planned |
| Phase 4 — measured efficiency and scale | Reproducible comparison runs; safe kernel autotuning; three profiles; telemetry; multiple and mixed GPUs; Vega 64/the reference host and further architecture validation | Planned |
| Phase 5 — desktop experience | Windows/Linux wizard over the same headless interfaces; external official wallet handoff; installation/sync progress; explicit Start/Stop; useful error and sensor states | Planned |
| Phase 6 — release qualification | Windows/Linux builds, license and dependency notices, corresponding source, clean-machine checks, opt-in endurance tests, documented support matrix and reproducible performance results | Planned |

## First implementation task

Build an **offline C++20 Cuckaroo29s verification and fixture harness**, without
GPU execution, mining network connections or full GUI work.

1. Admit only the specifically licensed verifier/hash files needed, with origin,
   exact revision, license choice and notices. Use the official Swap v3.4.1
   verifier as the differential oracle; avoid pulling in the full daemon.
2. Establish public known-good full-size proofs from independently checked chain
   data or bounded offline reference generation. Record their source and license.
   Do not label invented or reduced-graph proofs as mainnet-valid.
3. Verify header-to-SipHash keys, chained block64 edge generation, strict sorted
   32-edge cycle checks, 116-byte cycle packing, BLAKE2b-256 and target arithmetic.
   Test zero/max nonce, endian boundaries, non-32 proof sizes, duplicates,
   disconnected/short cycles, out-of-range edges and exact target boundaries.
4. Replay synthetic jobs for the micropool and public-pool dialects. Preserve
   full-width IDs/difficulties; test stale/duplicate replies, job replacement,
   64-bit node extranonce versus 32-bit miner nonce and malformed messages.
5. Provide a CPU-only Windows/Linux build and focused tests. No mining on launch,
   downloads during tests, fee destinations or wallet-secret handling.

Exit: admitted-source notices and deterministic tests pass; verifier results
match the pinned node oracle; remaining dialect unknowns are explicit. This is
not an optimization task and does not establish GPU support.

## Gates that shape later work

- Obtain clear micropool/verifier permissions and complete dependency provenance
  before importing them. If unavailable, retain protocol knowledge and write a
  small independent service using the admitted verifier rather than copy code.
- GGM3 released GrinPro2 improvements for Cuckarood29, not a ready Swap engine.
  Any adaptation must restore and validate Swap's graph semantics.
- Measure CUDA/OpenCL memory use and driver behavior before choosing minimum
  VRAM or accepting architecture/OS support. Vulkan needs an evidence-based
  prototype and comparison before becoming a supported backend.
- Node installation needs verified official artifacts, safe extraction,
  cancellation, disk-space checks, version compatibility and an upgrade policy.
- Personal LAN mode initially directs all rewards to one public address. A
  custodial pool with balances and automated wallet payouts is outside this plan.
- Profile names describe objectives, never guaranteed speed or savings. Hardware
  controls are separate opt-in capabilities, not prerequisites for normal mining.
