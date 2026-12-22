<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Provenance

TST Swap Miner starts here as a clean repository. Its first commit is a snapshot of the TST Miner development repository (`TheSummerTriangle/tst-miner`), which remains the home of the full development history and the original qualification receipts.

| | |
|---|---|
| Source repository | `TheSummerTriangle/tst-miner` |
| Source branch and commit | `release/nvidia-1.0-integration` at `b82be680a7c0e2fc2a395c8f33c98d00a8a3a261` |
| Integrated from | PR #75 (README showcase) and PR #76 (brand identity, `tst-swap-miner` naming), merged as merge commits |
| Version | 2.3.0-early-access |
| License | GPL-3.0-or-later for TST code; third-party code keeps its own license (see [LICENSE-AUDIT.md](LICENSE-AUDIT.md) and `third_party/licenses/`) |

## What was changed to make the snapshot

- **Documentation redaction.** Documentation text went through the same public export that the corresponding-source archive uses (`tools/privacy_export.py`): private network addresses, personal paths, private evidence-store references, machine aliases and credential-looking command arguments are replaced. Source, library and license bytes are untouched. Machine names now read "the reference host" or "the reference RTX 3080".
- **Repository URLs** in user-facing pages point to `TheSummerTriangle/tst-swap-miner`. The pinned build inputs still name `TheSummerTriangle/tst-miner`, because that is where those commits come from.
- **Pinned Windows workspace base.** The Windows build starts from 45 files of a `tst-miner` commit that this repository does not contain. They are vendored in `research/x10.17-relay/cuda/workspace-base/` and checked file by file against `workspace-lock.json`. The result is identical to reconstructing from the original commit.
- **Build-input inventory** (`docs/build-input-inventory.json`) was re-hashed for the files above.

## What was left out

The snapshot leaves out material that is not needed to build, verify or use the miner:

- `docs/receipts/`: raw campaign evidence with hashes. Already excluded from corresponding-source archives. It stays in the original repository and the private evidence store; prose that names a receipt path is a historical pointer.
- `docs/PRODUCTION-HANDOFF.md`, the release-candidate ledgers (`RC-*`), Mocha 2.1 and 2.2 campaign pages, Console 2.0 and First Light pages, 2.2 release notes and readiness, and the DOC-001 and SHOWCASE-001 review notes and preview images.
- `research/aurel-002/` and `research/x10.17-digest/`: superseded research and handoffs. The Aurel code is in `src/`.
- `AGENTS.md`: internal development instructions.

Kept on purpose: all production source, tests, `tools/`, the full `research/x10.17-relay/` recipes that the release build reads, third-party sources and licenses, qualification summaries (hardware matrix, Windows qualification, CUDA validation, Sentinel, `LINUX-QUALIFICATION.json`), and the privacy and license audits. The original phase plan, development status page and release checklist are kept under `docs/archive/`.

## Documentation link repair

The pinned CUDA workspace snapshot (`research/x10.17-relay/cuda/workspace-base/`) differs from commit `3545e39f43aa70b43258925b6c6ef57bb6705dae` in two documentation files only: `src/README.md` and `third_party/README.md` had links to pages that were never part of the snapshot, and those links are now plain text. No source file changed. `workspace-lock.json` records the corrected hashes and inventory digests, and `docs/build-input-inventory.json` records the lock's new hash.

Historical documents that linked to pages already missing in the source repository (for example `CUDA-TRIMMING.md`, `research/x10/`) now point to retained documentation in this repository or describe those items as receipts held in the original development repository. The complete historical benchmark results are preserved in [Benchmarks](BENCHMARKS.md#retained-release-results) and [Development status](archive/DEVELOPMENT-STATUS.md#hardware-and-performance); the README shows one result per operating system.
