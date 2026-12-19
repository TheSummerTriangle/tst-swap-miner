<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Standalone public release audit

This document records what the integrated miner, launchers and packages need in
order to run independently of TST research infrastructure. It is an audit and
release-preparation record, not a new qualification claim.

## Public entry point

The intended public flow is download, extract, configure and run:

```sh
./tst-swap-miner --setup
./tst-swap-miner --diagnostics
./tst-swap-miner --run --config ~/.config/tst-swap-miner/config.json --profile default
```

`--diagnostics` never starts mining. `--setup` starts mining only when you choose
**Save and start mining** on its second screen; **Save and exit** never does. The
wizard writes one named profile atomically after a collision gate; diagnostics
prints a redacted local report and only writes a file when
`--diagnostics-export PATH` is supplied.

The launcher chooses the 12G or 8G solver from usable VRAM after resolving
effective configuration/profile/preferences/CLI overrides through the shared
admission policy (`docs/HARDWARE-ADMISSION.md`), forwards the full
argument vector and forwards SIGINT/SIGTERM/SIGHUP to the solver. The same
command works on Windows as `tst-swap-miner.exe --run --pool HOST:PORT --login
WALLET --pass x`.

Live mining continues until Ctrl+C/SIGTERM unless `--duration-ms`, `--shares`
or `--max-graphs` sets a session limit. `--output json` preserves the legacy
machine-readable report and event stream; the human console is the default on
interactive terminals.

## Dependency audit

| Dependency or service | Required for normal mining? | 2.1 status |
| --- | --- | --- |
| Official NVIDIA driver and `libcuda.so.1` / `nvcuda.dll` | Yes | Required. Shipping solvers use the CUDA Driver API and embed the CUDA 13.5 static Runtime API (`cudart_static`); R580+ / CUDA 13.x driver baseline (native cubins API 13000+, PTX fallback API 13050+). Physical qualification is separate. No toolkit is needed at runtime. |
| CUDA toolkit / `nvcc` | No | Build-time only. The package embeds `sm_86`, `sm_89`, `sm_120` SASS and `compute_86`/`compute_120` PTX. |
| glibc 2.35+ on Linux | Yes | Linux package target. The maximum referenced glibc symbol is below 2.35. |
| Host `libstdc++`/`libgcc` | CPU tools only | GPU solvers are statically linked; `tst-verify`, `tst-solve` and `tst-session` use the host runtime. |
| TST GPU coordinator | No | Optional read-only `/v1/coordinator` document only. No lease, heartbeat, pause/resume or hardware control. |
| External research lease/heartbeat | No | Not contacted. The only heartbeat is the internal supervisor/worker file. |
| MicroPool | No | The pool client speaks the documented Swap stratum dialect. MicroPool was the qualification pool, not a runtime dependency. |
| Local Swap node | No | Optional `node` monitor is disabled by default, loopback-only and read-only. |
| LAN address, SSH tunnel or private machine | No | Observatory binds loopback by default. Remote access is an explicit operator tunnel. |
| Custom NVDriver / driver modification | No | Only the official NVIDIA driver API is used. |
| Private repository, account, cloud service or telemetry upload | No | No account, telemetry or automatic upload. |
| Developer fee destination | No | Permanently zero. No fee scheduler, diverted nonce or bundled fee miner. |

### Internal watchdog heartbeat versus research heartbeat

`--watchdog-heartbeat PATH` is a private local file written by the supervised
worker and read by the parent watchdog. It is not sent to a coordinator, pool or
research service. The Observatory `/v1/coordinator` contract is read-only and
explicitly reports `coordinator_lease: unavailable`; it never acquires or
releases a lease and never emits an external heartbeat. Existing the reference host
coordination safeguards are unchanged: no lease acquisition, no LAN bind, no
remote control, no research-service dependency.

## Writable state

| Purpose | Location |
| --- | --- |
| Configuration discovery | `$XDG_CONFIG_HOME/tst-swap-miner/config.json` or `$HOME/.config/tst-swap-miner/config.json`; `%APPDATA%\tst-swap-miner` on Windows |
| Preferences | Same config directory, `preferences.json` (atomic replacement, corrupt backup) |
| Persistent statistics | `$XDG_STATE_HOME/tst-swap-miner/statistics.json` or `$HOME/.local/state/tst-swap-miner/statistics.json`; `%LOCALAPPDATA%\tst-swap-miner` on Windows |
| Guardian session journals | Explicit `--guardian-dir PATH` only |
| Observatory worker snapshot | Temporary file created by the supervisor; loopback API optional |
| Diagnostics export | Explicit `--diagnostics-export PATH` only; no default export, no upload |
| Logs/reports | Caller-selected paths; the package writes nothing to private infrastructure |

## Package contents

Linux: `tst-swap-miner` launcher, `tst-miner-12g`, `tst-miner-8g`,
`track-a-reference`, `tst-cli` (CPU-only combined CLI including setup and
diagnostics), `tst-verify`, `tst-solve`, `tst-session`, licenses,
`manifest.json` and `README-LINUX.md`.

Windows: `tst-swap-miner.exe` launcher, `tst-miner-12g.exe`, `tst-miner-8g.exe`,
`track-a-reference.exe`, required `tst-cli.exe` (CPU-only combined CLI
including setup and diagnostics), licenses, `manifest.json` and
`README-WINDOWS.md`.

`tst-solve` is a reduced-graph development tool and `tst-session` is an offline
protocol simulator. Neither is required to mine; the production entry point is
`tst-swap-miner`.

## Compatibility and support boundary

- Release-qualified: NVIDIA GeForce RTX 3080 12 GB on Windows x64 and Linux
  x86_64, with the retained parity, proof-verification and pool receipts.
- Built but community verification pending: RTX 40-series and RTX 50-series
  images.
- Not supported: AMD, mixed-vendor rigs, unlisted NVIDIA architectures,
  non-SCH1 engines and automatic tuning. Linux Constellation C3 and native
  Windows Constellation C4 multi-device orchestration are implemented, but
  physical multi-GPU qualification is pending; it is not yet a support claim.
- Missing hotspot/memory sensors are accepted. The console omits unavailable
  measurements and never substitutes zero.
- GPU board energy is reported separately from total system electricity.
  Integrated-power estimates are labelled as estimates. Historical cost is an
  estimate for covered board-energy samples, never a fabricated full-system
  measurement.

## Release blockers recorded by this audit

1. The 2.1 source changes require a fresh CPU and GPU package build. The
   qualified CUDA kernels were not modified, but no 2.1 package is claimed
   qualified by this document.
2. The Linux launcher links `libcuda.so.1` at load time. On a host without an
   NVIDIA driver even `--help` and configuration commands fail at the dynamic
   loader. This is acceptable for a mining target but should be documented or
   changed to a deferred driver load before a broad public release.
3. Native Windows console/keyboard/ANSI/width/socket behavior and physical
   Guardian sensor coverage remain unqualified.
4. The historical Windows package hash `0bdb5d51...` and the Linux lookalike
   archive name remain provenance items. Use only the byte-matching receipts in
   `PRODUCTION-HANDOFF.md` and `LINUX-QUALIFICATION.json`; do not substitute a
   lookalike package.
5. Live pool/micropool use of the 2.1 console, Guardian reporting and partial
   electricity accounting is not claimed by the CPU-only campaign. The existing
   live deployment was observed read-only and was not restarted or modified.
6. No long-duration/power-loss statistics or energy/performance claim is made
   beyond the retained receipts and synthetic accounting tests.
