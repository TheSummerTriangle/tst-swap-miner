# Evidence — dual-worker relay offline validation

**Date:** 2026-12-10 (UTC). **Host:** the reference host, Linux 7.0.0-48-generic x86_64.
**Compiler:** g++ (Ubuntu 15.2.0-16ubuntu1) 15.2.0. **Sanitizers:** ASan/UBSan and
TSan from the same toolchain. **No CUDA, no GPU, no the reference host contact.**

## Reference hashes (verified before build)

| File | SHA-256 | Result |
|---|---|---|
| `graph.hpp` (`graph.r39b.hpp`) | `923dcc1747cd4e28e56691e3ec08d2d28278d42ed2517bd0ebbf016974d06dd6` | match |
| `compress.hpp` (`compress.r39.hpp`) | `712dd7ef34296834cc78817f73af92c5063447eb3ad9fd775b464d168e7842d7` | match |
| `bitmap.hpp` | `dcd2019aa5a0020ef790d86cd2d239b08c362eeb521de3540b06bc9826804626` | match |
| `x10_cycle_search.hpp` (padfix) | `6dececef8f1331fb6286384f29ebcf438a68265aca818929dc720e859d3425b5` | match |
| baseline relay `tail_pipeline.r39d.hpp` | `2862bea0b587f144c40f9a10f2baf4199229f7da57242c1a3f970818fadd5959` | pinned |

## New-file hashes

| File | SHA-256 |
|---|---|
| `tail_pipeline.hpp` | `1ba0e07435166394348bad946b4de5a84ecbc7753cf12d2a5fad83ac7df5fa6b` |
| `check_relay.cpp` | `8ef97a54424a283ac9fc0a8fb5837e868a83f2d70d7264bfc5237001dad3589c` |
| `check_host_compat.cpp` | `e1fd1cbd601c47c46a10f383e362a25e82162a842734f80665f05b62f10b07ce` |
| `CUDA-INTEGRATION-REVIEW.md` | `73f5f58774154401795c355cccaaea1a092d9fe25ad9becc4d8c7bfc6356add0` |
| `CMakeLists.txt` | `4b264144e2f2b1a1ec51ea2a6ed8cc172a6746a4f1caabc96290d8021a3c08d2` |
| `build_and_test.sh` | `8c404db9b480a4034bf9d7df6abeee00d78af4c3735306aa560dd16a41586041` |

## Commands and results

```
$ ./build_and_test.sh
reference graph.hpp 923dcc...
reference compress.hpp 712dd7...
reference bitmap.hpp dcd2019...
reference x10_cycle_search.hpp 6decec...
== plain ==
X10.17 padfix reference and dual-worker relay checks passed
X10 compressor, cycle search and host pipeline checks passed
== address+undefined ==
X10.17 padfix reference and dual-worker relay checks passed
X10 compressor, cycle search and host pipeline checks passed
== thread ==
X10.17 padfix reference and dual-worker relay checks passed
X10 compressor, cycle search and host pipeline checks passed
all offline relay checks passed
```

Repeat stress of the plain binary: **30/30 passes** (no timing flakes).
CMake path (`-DX10_REFERENCE_DIR=...`) builds and runs both binaries.

## What was exercised

- Pinned compressor and cycle-search reference checks.
- RP-046 D1 padfix: padding records ignored, non-padding out-of-range endpoint
  still faults.
- Serial vs one-worker vs two-worker: identical publication order, retries and
  per-graph results.
- Two workers search different graphs concurrently (`search_max == 2`); the
  W3 host test also reaches `search_max == 3`; one
  worker never does.
- Recovery is serialized (`recover_max == 1`, zero concurrent entries).
- Trim, search and recovery faults: one retry each, on the caller, in order,
  after every lane is drained (`retry` asserts no worker is active).
- Backpressure: measured max in-flight is exactly `workers + 1`; the caller
  blocks on a slow search instead of dropping work; search stalls and recovery
  waits are counted separately.
- Cancellation: stop propagates, no incomplete publish, no hang.
- Worker failure and retry failure: propagate after a safe drain.
- 224-graph capacity sweep for both worker counts; adjacent faults; boundary
  counts (0, 1, workers, workers+1, workers+2); prepare failure; recovery wait.
- Slot-active ownership check (no slot reused while a graph is in flight).
- Recovery negative control: at least two recovery entries were observed while
  `recover_max` stayed 1.
- More than three workers is rejected.

## Not validated here

- The real `swap_sm86` backend still needs per-slot host survivor storage for
  `workers + 1` slots and must keep the same recovery mutex. That change needs
  CUDA and an the reference host lease.
- No throughput, latency, power or memory-overhead numbers: those belong to the
  the reference host 2×2 in `PROTOCOL-2X2.md`.
- the reference host connectivity remains a separate blocker; no connection was attempted.
- The CUDA integration blockers B1–B4 and requirements R1–R9 are recorded in
  `CUDA-INTEGRATION-REVIEW.md`; they are not fixed by this host prototype.

## Independent review

A fresh-context independent review was obtained and is recorded in the PR
discussion. It found no host-relay correctness blocker, confirmed the slot ring,
lane mapping, final drain, ordered publication, retry-on-caller and lifetime
handling, and raised the metric/unwind findings now fixed in this revision plus
the CUDA blockers above. It is advisory; no self-merge.
