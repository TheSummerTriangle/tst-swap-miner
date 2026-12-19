# D-ship: guard on, tail-copy race fixed

> **Track A promotion prep (2026-12-12, DO NOT MERGE until S2-R passes).**
> `cuda/ship_build.py` is the ship recipe (a port of tst-research
> `analysis/d_ship_limit/dl_build.py`). It defaults the aliased late-round trim
> (`-DX10_ALIAS_TRIM=1`) that passed Track A S2 in tst-research #129. The
> dship2 path described below remains selectable with `ship_build.py --dship2`
> and stays the fallback until the S2-R repeat passes. This document still
> describes the dship2 ship build. `SHIP-BUILD.md` lists the flags and the
> receipt comparison.

Supervisor decisions, 2026-12-11 (recorded in tst-research RP-052):

- The host K20 hand-off (K′) is parked. The build to ship is D (TRC-40 + padfix
  + relay), made safe first.
- **Guard in D: on.** The correctness gate is solution-set parity, so D no
  longer has to stay byte-identical to d008f7d. The edge/node-cap guard now
  runs in every build: a search list longer than
  `min(MAXEDGES, MAXNODES, compressor SIZE)` (D: 2^20; K′: 2^23) faults with
  `X10_TAIL_CAPACITY` and takes the exact V2 fallback instead of being
  inserted. `X10_SEARCH_CAP` is a test hook that lowers the limit.
- **Tail-copy race: fixed in D.** The tail D2H from `bufferB` ran on
  `copyStream` while the next graph's SeedA, which writes `bufferB` through
  `bufferAB`, was already allowed to start: the next trim waited for the copy
  only before Round 0. The survivor host buffers are pinned, so the copy really
  is asynchronous. The tail now leaves `bufferB` by a device-to-device copy on
  the trim stream (which the next SeedA follows in stream order), and the D2H
  reads the dedicated `cutDev`. This is the staging K′ used for its 10,000-graph
  parity. `X10_TAIL_COPY=direct` restores the legacy copy and
  `X10_TAIL_COPY=serial` makes the next trim wait for the D2H before SeedA; both
  exist for the predeclared race test.
- **Traced D runs** (survivor digest, padding trace, dumps) now wait for the
  tail D2H before reading the edges. Before this, the trace read the host
  buffer while the copy could still be running. Timing runs set none of these
  variables and do not wait.
- **Over-64 solutions:** `X10_V2_SOLUTION_LIMIT` (default 64) is a build knob.
  The forced test builds with 1 and forces the V2 fallback (`X10_SEARCH_CAP=0`)
  on graphs with two solutions. The run must fail loudly (V2 reports
  `solution_limit` and `run_fallback` throws), never publish a partial set.

## Checks

- `check_d_ship.py`: D's sources (the K′ blocks reduced away by
  `check_k_gating.reduce_k0`) equal d008f7d plus the reviewed `D-SHIP.patch`
  exactly. `--base-dir` takes the d008f7d blobs when there is no git checkout.
- `check_k_gating.py` still checks that every K′ change is an
  `#if X10_K_HANDOFF` block; its base for D is now d008f7d + `D-SHIP.patch`.

X10.17 with a survivor-digest probe is in `../x10.17-digest/`.
