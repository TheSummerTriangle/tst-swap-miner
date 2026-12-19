<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Windows ship hashes

**the reference host deterministic-build check passed (2026-12-12).** The [CONFIRM result](https://github.com/TheSummerTriangle/tst-research/issues/24#issuecomment-7659551901) records SCH1-64K 61.9323 ms vs Track A schedule 0
62.3097 ms, +0.3774 ms pooled, 3/3 blocks >=0.30 ms, 10,000-graph parity with
346/346 verified proofs.

Use these SHA-256 values for raw `tst_x10_swap.exe` checks. Keep the historical
#129 hashes with the original test results.

| Build | Raw SHA-256 | Status |
|---|---|---|
| Track A default (SCH1-64K) | `0c823226814509186bd34110a753c3584ed06fbc3092aff0a55551d020b7834f` | Two clean `ship_build.py` checkouts and the CONFIRM binary matched byte for byte |
| Track A schedule 0 (`--track-a-s0`) | `71febe4a672336eb3ca3080e01ee89930403b0a01ed4fbc91754039c5fae69e7` | Byte-identical to the previous main default |
| dship2 (`--dship2`) | `1fd8b5be41541e4e0d24a3c22657e6dd967dfc5655b21ca37d67e691cfcac1e5` | Matched the #6 pin and both recorded GPU sections |

## Reproduce

Use the [ship recipe](SHIP-BUILD.md) with the pinned inputs, a checkout with
LF source bytes and the dship2 commit in its history. The reference environment
was Windows x64, MSVC 19.52.37029.0, CUDA 13.5.37, CMake 4.5.1 and NMake.

Run `python cuda/ship_build.py` for the SCH1-64K default,
`python cuda/ship_build.py --track-a-s0` for the previous Track A, and
`python cuda/ship_build.py --dship2` for the fallback. Use a fresh absolute
`X10_SHIP_ROOT` per build to retain all manifests. Check
`variants[0].exe_matches_receipt` in `out/ship-build-manifest.json`. The command exits nonzero on a raw hash mismatch.

The script creates `C:\tst-ship-v1` exclusively for the source trees and V2
workspace. It refuses to reuse an existing directory and removes its own
stage on exit. Run builds sequentially. The compiler probe enables
`/experimental:deterministic` when supported. The link uses `/Brepro`.

## Reference host verification

Source `643b48eed5ae2b0600145f6b2d519c5232466cb1`, rebased on main `2b2373d`. Two clean Windows checkouts under
the `the reference host:cpu` lease produced identical SCH1-64K files. Both matched the retained
CONFIRM executable and its two GPU sections byte for byte.

| SCH1-64K section | Raw bytes | SHA-256 in both default builds and CONFIRM |
|---|---:|---|
| `.nv_fatb` | 670,208 | `84de1c466a5f51388ef73a58d6cdc6190757e52b4e33c78ca123a71ca2e0dd3d` |
| `.nvFatBi` | 512 | `2310cdd160ecb89806eeccffbd645c84c0212c8084492d5eab33acc732854872` |

The initial rollback build used byte-identical generated CMake and the same
compiler defines as main. Its GPU sections matched main. The added `-s0`
suffix in staging paths changed source paths embedded in the host executable.
Both Track A modes now use the original staging paths, and the rollback again
matches the full main executable byte for byte.

| Build | Ship manifest SHA-256 |
|---|---|
| track-a-s0 | `4140ee99b29bc8a81d0265db03204700a21d4ea79c933b609cc6e7fb020322e4` |
| default-a | `54adb13b313b9d968e1cd91b167d15abbaa46a256f78993d545b771c20790192` |
| default-b | `bd359c5697a903f7e136ce3763c327d4e8cef7e677e6f4aa54cd129631a1b097` |
| dship2 | `6acdead4880b183f375e76eab18765a031139714674cc0615c5ae3f4deb8baea` |

## Earlier schedule-0 and dship2 verification

On 2026-12-12, two independent checkouts with separate output directories
produced byte-identical files within the schedule-0 Track A and dship2 arms,
without timestamp edits. Both embedded GPU sections matched the corresponding
#129 binary byte for byte in all four builds. The check used CPU builds only.
No miner was run.

| Arm | Section | SHA-256 shared with #129 |
|---|---|---|
| Track A schedule 0 | `.nv_fatb` | `5473723256b2e8b8416ab43cc1a37e3aecdeca547294c19d9a9a464fbb0f67ee` |
| Track A schedule 0 | `.nvFatBi` | `8d8c4b280e6ef61a63831ba92d420a80ba302fa19abac268527e5717c2bd5bf9` |
| dship2 | `.nv_fatb` | `c3d9a29565d014e8ec63fd7aab2a31cb2e76c4fcfc592977367881b4393e5840` |
| dship2 | `.nvFatBi` | `0e7f74587153a2823736c65b15b89dadc15d2bb84cf7b569a58aebf06ee875f2` |
