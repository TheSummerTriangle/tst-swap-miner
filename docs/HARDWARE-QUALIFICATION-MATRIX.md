<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# PKG-001 hardware release qualification matrix

> **Update 2026-12-18 (D5 superseded):** the Windows Guardian thermal-sensor/PCI defect recorded below for the frozen PKG-001D candidate (source `461e9e1`) is **resolved**. Root cause was a `DeviceInfo` ABI mismatch in the shipping pool CUDA runtime, fixed by commit `46dbcae` (`fix(ship): align pool CUDA runtime ABI with current header`). Closure evidence: fresh native Windows focused Guardian session with `guardian.pci` set (threshold 50 °C / hysteresis 5 °C; pause/recovery, operator precedence, durable state, exit 130, no orphan; 4 assertions PASS) in `receipts/2026-12-17-rc-002b3/README.md` §6.5 and `guardian.json`; independent confirmation in the AUD-001 findings (FIXED-001) and verification matrix (A5). The PKG-001D receipts remain unchanged as historical records of the frozen candidate; D5 FAIL below describes that candidate only. Final-candidate Windows qualification of the MOCHA stack is still outstanding.

Status: **PKG-001D completed native Windows RTX 3080 12 GB qualification for
D0–D4 and D7 with D5 FAIL (Guardian thermal-sensor/PCI defect; **later resolved, see update above**); D6 is
exploratory only; all other physical/hardware rows remain NOT RUN**. This
matrix preserves the original PKG-001 planning and historical evidence below;
the updated PKG-001D physical row is recorded in
`docs/receipts/2026-12-15-pkg-001d/` and the appended PKG-001D section. This
matrix is an evidence ledger, not a performance claim or authorization to
execute on hardware. Canonical tracker: `tst-miner#37` (REL-001) and
`tst-research#191`; work package: `tst-miner#42` (PKG-001).

## Candidate identity

- Frozen unified candidate source:
  `461e9e1220a3b3aa243ec6ca41b4ad90a2f0a28e`; exact Linux and Windows package
  identities, corresponding-source identities, qualification manifest and
  remaining gates are recorded in `docs/receipts/2026-12-15-pkg-001c/`.
- Preserved Windows build/package/runtime-control evidence at the same source:
  `docs/receipts/2026-12-15-pkg-001b/`; Linux build/package evidence at the
  same source: `docs/receipts/2026-12-15-pkg-001c/`. At the PKG-001C point,
  direct Windows/Linux archive comparison was BLOCKED until the retained
  Windows candidate archives became locally available; **PKG-001D closed C5
  PASS by direct retrieval/byte comparison (see appended section)**.
- Physical/hardware rows in this matrix: as of PKG-001C **NOT RUN / BLOCKED**;
  PKG-001D now records native Windows RTX 3080 12 GB results (D0–D4/D6–D7;
  D5 FAIL on Guardian thermal-sensor/PCI defect, since resolved by `46dbcae`). All other rows remain
  **NOT RUN / BLOCKED** (procedure:
  [`WINDOWS-QUALIFICATION.md`](WINDOWS-QUALIFICATION.md); original matrix below
  preserved for history, PKG-001D section appended).
- No candidate package may be published or promoted from this matrix until all
  mandatory rows and gates pass and the supervisor/operator approve.
- Prior package evidence (including qualified RTX 3080 12 GB historical results
  and the `190ecf9` Linux package identities) is historical reference only and
  does not automatically qualify the PKG-001 candidate.

## Mandatory representative rows

Every core row requires **native Linux x86_64** and **native Windows x64**
execution with the frozen candidate package and its exact recorded hashes.
Each row needs a physical 8 GB representative and a physical higher-memory
representative for each architecture generation. Model substitutions within
the same generation/VRAM class require recorded rationale and supervisor
acceptance. A compiled `sm_86`/`sm_89`/`sm_120` image or successful device
detection is not qualification.

| Generation / class | Required representative | Layout(s) | Linux x86_64 | Windows x64 |
| --- | --- | --- | --- | --- |
| Ampere 8 GB | RTX 3060 Ti 8 GB (`sm_86`) | 8G | **NOT RUN** | **NOT RUN** |
| Ampere > 8 GB | RTX 3080 12 GB (`sm_86`) — starting representative | 8G/12G | **NOT RUN** (prior package historical only) | **PKG-001D: D0–D4/D7 PASS; D5 FAIL on frozen PKG-001D (Guardian defect; **resolved by `46dbcae`, see update**); D6 exploratory; H2 public pool / H3 1h+24h / H4 paired gate NOT RUN** |
| Ada 8 GB | RTX 4060 8 GB (`sm_89`; 4060 Ti 8 GB only by recorded substitution rationale) | 8G | **NOT RUN** | **NOT RUN** |
| Ada > 8 GB | RTX 4080 16 GB (`sm_89`) | 8G/12G | **NOT RUN** | **NOT RUN** |
| Blackwell 8 GB | RTX 5060 8 GB or RTX 5060 Ti 8 GB (`sm_120`) | 8G | **NOT RUN** | **NOT RUN** |
| Blackwell > 8 GB | RTX 5060 Ti 16 GB (`sm_120`) — starting representative | 8G/12G | **NOT RUN** (exploratory research only) | **NOT RUN** |
| Blackwell flagship target | RTX 5090 32 GB (`sm_120`) | 8G/12G | **NOT RUN** | **NOT RUN** |
| Additional coverage (desirable) | RTX 3090 24 GB, RTX 4090 24 GB, RTX 5080 16 GB | as admitted | **NOT RUN** | **NOT RUN** |

The six core model/class rows (3060 Ti 8 GB, 3080 12 GB, 4060 8 GB, 4080 16 GB,
5060/5060 Ti 8 GB, 5060 Ti 16 GB) on both native OSes are mandatory. Flagship
RTX 5090 coverage is prioritized but is not a substitute for physical 8 GB
coverage. Physical 8 GB is not a software VRAM cap; do not assert 12G layout
support on 8 GB hardware.

## Gates per model / OS row

Each row is recorded separately per artifact and per OS. Every cell must state
PASS / FAIL / BLOCKED / NOT RUN / EXPLORATORY with a receipt pointer.

| Gate | Required evidence | PKG-001 status |
| --- | --- | --- |
| H0 Identity and host | Model/revision, redacted UUID, native OS/kernel, official driver release and CUDA API (compatible execution API >= 13000 for native cubins; PTX fallback API >= 13050; API 13050 baseline is not automatic physical qualification), frozen package/solver/source hashes, free/peak VRAM, stock power/clock settings, CPU/RAM, admitted layout selection. | **NOT RUN** |
| H1 Correctness and independent verification | Full 10,000-graph golden parity (survivors/digests and 346 proofs per admitted layout) on reference platform; per-row 224-graph/6-proof exact screen plus full 10k/346 parity on at least one representative per architecture/OS and physical 8 GB rows; independent pinned CPU verifier; mainnet fixtures; negative controls; forced-fault safe recovery. | **NOT RUN** |
| H2 Pool acceptance and reconnect | Controlled pool plus at least one independent public XWP pool under separate authorization; accepted shares, verified difficulty/job changes, failover/reconnect, stale/duplicate accounting, zero miner-invalid shares; no private infrastructure exposure. | **NOT RUN** |
| H3 Endurance | 10-minute smoke + 1-hour qualification per required physical model/OS row; 24-hour endurance on one representative per generation/OS (72 hours desirable); no faults/crashes/leaks/invalid shares; recovery and VRAM release. | **NOT RUN** |
| H4 Paired performance and energy | Paired baseline vs candidate on same hardware/driver/settings; useful current-job g/s, steady/complete rates, board J/graph separate from wall/system energy, CPU/VRAM needs, power settings; proposed <=1% default-path regression, <=0.5% console/telemetry overhead, <=2% energy-efficiency regression, with noise/confidence handling and no unsupported claims. | **NOT RUN** |

## Evidence reuse and non-substitution rules

Existing qualified research evidence may be reused **only** for methodology,
baselines, reference fixtures, field definitions or as a prior-package control;
it never substitutes for running the frozen PKG-001 candidate on the required
native OS and physical hardware.

| Existing evidence | Classification | Use in PKG-001 matrix |
| --- | --- | --- |
| Historical RTX 3080 12 GB Windows/Linux packages and 10k/346 parity (miner #21/#25/#27/#28; research README) | Qualified for historical package, not PKG-001 | Reuse methodology, baseline controls and proof-verification procedure; rerun all H0–H4 gates with the PKG-001 candidate. |
| RTX 5060 Ti 16 GB native R595 compatibility screen (research CON-001/CON-003) | **Exploratory** (API 13020 exploratory policy, host image/quota gaps) | Context only; cannot satisfy Blackwell release rows or H1–H4. |
| RTX 5060 Ti native T1 stage the reference host (research CON-005; 224/224 graphs, 6/6 proofs, 3 repeats) | **Exploratory** research | Context / harness reference only; not release parity or endurance qualification. |
| RTX 5080 WSL2 result (research BW-WSL-001) | Reported exploratory WSL2, under review | Never substitute for native Windows; keep out of release PASS fields. |
| RTX 5090 native attribution (research CON-006) | Preparation only, unexecuted | Not evidence; requires authorized physical execution. |
| RTX 4080 campaign preparation (research CON-002; Ada standby) | Prepared only, no physical result | Not evidence; requires authorized physical execution. |
| Dual RTX 5060 Ti CGM-001 scaling | Exploratory multi-GPU research | Out of scope for single-GPU PKG-001; do not infer single-GPU or multi-GPU release support. |
| Synthetic admission/VRAM tests and portable CPU fixtures | Synthetic / CPU-only | Qualify policy and tooling only; never physical hardware or pool evidence. |

No exploratory, synthetic, WSL or historical-package result may be promoted to
a native release row. Missing board-power or temperature sensors must be
recorded as unavailable, never as zero.

## Per-row execution record template

For each model/OS row record in the package receipt or linked private receipt:
`row_id`, `generation`, `gpu_model_revision`, `gpu_uuid_redacted`,
`memory_mib`, `os`, `kernel_build`, `driver_version`, `driver_api`,
`package_sha256`, `source_sha256`, `solver_sha256`, `layout`,
`free_vram_mib`, `peak_vram_mib`, `cpu`, `ram`, `stock_settings`,
`h0_status`, `h1_full_10k/346_receipt`, `h1_screen_224/6_receipt`,
`h2_pool_receipts`, `h3_10m/1h/24h_receipts`, `h4_pair_receipts`,
`energy_boundary` (`board` vs `wall`), `known_limitations`, and final
`PASS|FAIL|BLOCKED|NOT RUN`.

## Coordination and boundaries

- The Ada (CON-002/AD-L1/AD-L2) and Blackwell (BW-P1/BW-CHAR/BW-OPT/CON-005/etc.)
  research lanes continue independently; this matrix does not pause, re-scope or
  alter their branches, runs or evidence. Consume only published, reviewed
  research summaries.
- No GPU execution, the reference host interaction, paid provisioning/rental, hardware or
  driver change, deployment, public release or production signing is authorized
  by this document. Physical/native qualification requires separate operator
  authorization and an authorized host for each row.
- Keep private evidence private; publish only sanitized summaries, hashes and
  receipt pointers. Advisor/independent review is required before candidate
  promotion.

## PKG-001D physical qualification update — 2026-12-15

**Candidate:** frozen source `461e9e1220a3b3aa243ec6ca41b4ad90a2f0a28e`;
Windows package `5b6cf015e1a4558b5b081a3b5f6c2e4f5eda74eda1c23ccb8517b3f47a497be5`.
**Receipt:** `docs/receipts/2026-12-15-pkg-001d/`.
Historical rows and evidence above are preserved unchanged. Direct
Windows/Linux corresponding-source archive comparison is now **PASS** (C5
closed by retrieval and byte comparison of retained original Windows
artifacts).

| Model / OS row | H0 Identity/host | H1 Correctness | H2 Pool | H3 Endurance | H4 Paired perf/energy | Overall row |
| --- | --- | --- | --- | --- | --- | --- |
| RTX 3080 12 GB / native Windows x64 | **PASS** | **PASS** (224/6 and 10,000/346 exact per layout; 692/692 independent proofs; fixtures + negative controls) | **NOT RUN** (offline loopback only) | **10-min offline PASS; 1h/24h NOT RUN** | **NOT RUN** (exploratory characterization only) | **D5 FAIL on PKG-001D; resolved by `46dbcae` (see update)** (Guardian thermal-sensor/PCI 0xC0000005 defect; all other D0–D4/D6–D7 evidence complete) |
| RTX 3060 Ti 8 GB / native Windows x64 | **NOT RUN** | **NOT RUN** | **NOT RUN** | **NOT RUN** | **NOT RUN** | **NOT RUN** |
| RTX 3080 12 GB / native Linux x86_64 | **NOT RUN** (build/package evidence only; prior package historical) | **NOT RUN** | **NOT RUN** | **NOT RUN** | **NOT RUN** | **NOT RUN** |
| All Ada / Blackwell / flagship rows | **NOT RUN** | **NOT RUN** | **NOT RUN** | **NOT RUN** | **NOT RUN** | **NOT RUN** |

- **Software 8G layout on physical 12 GB RTX 3080** was exercised and passed
  correctness/memory/runtime checks, but is **not** physical 8 GB hardware
  qualification; the physical RTX 3060 Ti 8 GB row remains outstanding.
- **D5 defect (historical; resolved by `46dbcae`):** Guardian with `guardian-pci` (required for thermal limits)
  crashes the frozen Windows worker with `0xC0000005` (fault offset `0x114e2`);
  Guardian without PCI/thermal limits works. Preserved in
  `defect-guardian-windows-pci.json`; frozen candidate was not modified.
- **D6 exploratory** board-only energy/throughput characterization is in
  `exploratory-performance-energy.json`; no controlled regression-gate claim.
  Paired baseline/candidate campaign is prepared in
  `performance-energy-campaign-plan.json` (not run).
- Offline loopback runtime is not public-pool qualification; 10-minute smoke
  is not 1-hour or 24-hour endurance qualification. Remaining gates are listed
  in `remaining-qualification-gates.json`.
