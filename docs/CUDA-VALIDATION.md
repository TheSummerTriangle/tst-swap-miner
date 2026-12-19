# Native CUDA validation — 2026-12-03

Branch `phase2a/cuda-validation`, based on solver `9918275`.
**Native reduced correctness and all four sanitizer checks pass.**
The authoritative positive mainnet fixture gate remains open. Bounded synthetic
29-bit feasibility execution passed; no live mining or optimization campaign.

## Environment and installation

RTX 3080 12 GB, compute capability 8.6; Windows 11 Pro N 25H2 (build 26200),
existing NVIDIA driver 621.01. CUDA 13.5.37, Compute Sanitizer 2026.4.0.0,
Visual Studio 2026 Build Tools 18.12.1 (x64 MSVC toolset 14.52.37025),
Windows SDK 10.0.26100 and CMake 4.5.1. No IDE or driver update. Process-local
vcvars64/CUDA environment; independent project workspace. Installation requested
a reboot (3010); none performed. Compilation and execution worked without it.

The failed cached installer OPC was truncated (23,166,976 bytes). Fresh Microsoft
OPC: 68,642,905 bytes, SHA-256
`4b9c785857b036c66a1b808cc92d92b40ee1598c629516738b177e602aade311`,
matching the official download URL digest. ZIP integrity passed. Its signer
required the absent Microsoft Windows Code Signing PCA 2024; Windows reported
PartialChain. Root CA 2010/2011 were already trusted. Date was within validity
periods; a small clock offset was not an expiry cause and no clock change was made.

The intermediate came from the certificate URL linked by
[Microsoft's troubleshooting procedure](https://learn.microsoft.com/en-us/troubleshoot/developer/visualstudio/installation/install-failure-2017-later-versions).
SHA-256 fingerprint:
`fe229efc927f6d77b738896752a21803a59736baa17bf5be9a50c72e219cbcd2`.
Its signature verified against the official Root CA 2010, whose fingerprint matched
the reference host's existing trusted root. Imported with Microsoft's documented `certutil
-addstore CA` command into Local Machine Intermediate Certification Authorities;
no intermediate was promoted to a root. Fresh OPC package signature and the
bootstrapper's subsequent package verification both succeeded. No security checks
were disabled. See also [Microsoft's offline certificate instructions](https://learn.microsoft.com/en-us/visualstudio/install/install-certificates-for-visual-studio-offline).

A temporary account/loopback-port-restricted SSH proxy downloaded the minimal
C++/SDK layout. Telemetry/unrelated destinations stayed denied. Installation used
`--noweb`. Original SSH configuration was restored byte-for-byte, validated, and
fresh SSH connectivity checked; proxy settings/tunnel/listener removed, WinHTTP
and system proxy direct. The required intermediate remains installed. Driver,
clocks, power settings, routing, existing projects and suspended node preserved.

## Essential results

- Minimal SM 8.6 CUDA allocation/kernel/copy test: passed.
- Complete native Release build: passed. Fixed Windows min/max macro collision
  using NOMINMAX; supplied an MSVC-x64-only endian-constant shim for the unchanged
  official oracle's POSIX header dependency. No consensus algorithm changed.
- Seven focused CTest checks: passed (CPU solver/CLI, PTX embedding, CUDA host
  pipeline/resource interfaces/help, Stratum protocol). Full fixture-gated CTest
  was not represented as passed.
- Native 10-bit seed 0/nonce 18 and 12-bit seed 0/nonce 0 results match CPU reference;
  the positive 32-edge reduced proof passes the official modified reduced oracle.
  Eight native assertions include allocation-budget enforcement, resource cleanup
  and stale cancellation after an actual generation kernel. Cancelled work emits
  no candidates/completion.
- One 10-bit CLI graph: complete, one proof, 1,024 edges, 46 survivors, 16 trim
  passes. Solver elapsed **0.1438858 s**, **6.949956 reduced graphs/s**, including
  setup/teardown. Generation 0.0001027 s; trimming 0.0010545 s; recovery 0.00012 s.
  Device payload 25,604 bytes; combined payload high-water 30,152 bytes. These are
  tiny synthetic results, not mainnet throughput or total physical VRAM figures.
- Watchdog sampling during native validation observed peak **196 MiB** total GPU
  memory, baseline/after **0 MiB**, peak temperature 28.25°C. This is a sampled
  high-water observation, not an exact peak or a full-size memory requirement.

## Sanitizer completion and bounded full-size feasibility

Explicit operator authorization resolved the WDDM initialization blocker using
[NVIDIA's documented debugging interface](https://docs.nvidia.com/compute-sanitizer/ComputeSanitizer/#windows-specific-behavior).
Original registry key and EnableInterface value were both absent (recorded before
writing). Created HKLM\SOFTWARE\NVIDIA Corporation\GPUDebugger\EnableInterface as
DWORD 1; left enabled. Original and final GraphicsDrivers Tdr* value sets were
both empty; no TDR settings changed. No driver, tuning, network, daemon or Vega
infrastructure changes.

Compute Sanitizer 2026.4.0.0 ran each tool against `tst-cuda-solver-tests --native
--run`, with `--error-exitcode 99`; memcheck also used `--leak-check full`.
All eight reduced native assertions passed under each tool:

| Tool | Exit | Result |
| --- | --- | --- |
| memcheck | 0 | 0 errors; 0 bytes leaked in 0 allocations |
| racecheck | 0 | 0 hazards, errors or warnings |
| initcheck | 0 | 0 errors |
| synccheck | 0 | 0 errors |

These are focused reduced-graph checks, not full-size sanitizer coverage.
Racecheck checks shared-memory hazards; these kernels use global storage/atomics.
No CUDA defect was confirmed. Added `cpu_recovery_seconds` to distinguish CPU
allocation/adjacency/cycle search from the existing recovery interval, which also
includes GPU compaction and transfer. Native Release rebuild and 1,228 host/emulated
assertions pass; native memcheck passes again after the host timing addition.
Kernels and consensus behavior unchanged.

Two single-graph offline synthetic feasibility executions completed: the first
established execution, the second measured the new CPU-only timer. No sweep,
warmup campaign or optimization. Both used seed 0, nonce 0, 29 bits, 64 trim
rounds (128 partition passes), default survivor capacity 262144, default 16 proof
slots and device 0. CLI arguments:

```
--run --allow-full-size --edge-bits 29 --seed 0 --nonce 0
--memory-bytes 8589934592 --work-steps 300000000000 --timeout-ms 60000
```

Resource controls: 8 GiB combined payload budget, 512 MiB free-device reserve,
60-second cooperative deadline, 75-second external process-tree watchdog,
identity/sensor validation and 80 C thermal stop. Monitor samples every 200 ms
plus query overhead; no other GPU workload was observed (baseline VRAM 0 MiB).

| Measurement | Initial run | CPU-timed run |
| --- | ---: | ---: |
| Graph execution, including setup/cleanup | 4.3410446 s | 4.7717717 s |
| Completed graphs/s | 0.2303593 | 0.2095658 |
| Generation | 0.1456622 s | 0.1255316 s |
| Trimming | 3.7710518 s | 4.1941939 s |
| Recovery including compaction/transfer | 0.0623303 s | 0.0792851 s |
| CPU cycle recovery | not separately instrumented | 0.0702812 s |
| Sampled total peak VRAM | 6856 MiB | 6856 MiB |
| Sampled peak GPU temperature | 35 C | 34.72 C |

Each graph generated 536870912 edges, retained 118887 survivors and completed
207233175133 work steps, with zero candidates. Device payload 6982467588 bytes;
combined payload high-water 6987938822 bytes. Physical VRAM sampling is a lower
bound on the actual peak; payload accounting excludes driver overhead. VRAM
returned to 0 MiB after each run. These isolated measurements establish bounded
execution feasibility, not sustained mining throughput or proof qualification.

Authoritative positive mainnet fixture, consensus acceptance, stability and
release gates remain open. No merge, live mining or Swap daemon restart.
Private raw logs, monitoring JSON and original registry receipt are retained outside
Git; only synthetic measurements and sanitized environment details are published.
