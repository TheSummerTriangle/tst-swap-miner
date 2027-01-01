# Swap protocol client and offline lifecycle

Use `./tst-swap-miner --run --pool HOST:PORT --login NAME` (source builds: the `tst-session` target) to explicitly mine
Swap Cuckaroo29s with the CUDA solver over plain TCP. The compile-time coin registry
selects Swap by default. Use `--coin xwp` to select it explicitly. The launcher
and session reject unknown coin IDs before initializing the solver or opening
a socket. Use the loopback
simulation to exercise the same client with reduced CPU jobs.

## Protocol contract and source evidence

Reuse the [Phase 0 findings](UPSTREAM.md#pool-protocol-and-job-contract), especially
the pinned [micropool](https://github.com/swap-dev/micropool-gui/blob/3988c3ed5fed52f3b07dbd3b5bdfc7f774bb5500/main.js),
[public pool](https://github.com/swap-dev/cryptonote-swap-pool/blob/4733293df81a76ed74c5f71a89346e5d5ca19ec8/lib/pool.js)
and [reference messages](https://github.com/swap-dev/SwapReferenceMiner/blob/bb215d694d45a4312e5420b2acae0c020429f8d7/src/SharedSerialization/Comm.cs).
These establish Swap's newline-delimited JSON-RPC dialect; it is not Bitcoin's
`mining.subscribe` protocol or generic Grin's 42-edge job format.

| Exchange | Implemented representation |
| --- | --- |
| Authentication | `login` with `login`, `pass`, `agent`; accept correlated `ok`/`OK`, or a correlated initial `getjobtemplate` result containing the job |
| Work request/update | `getjobtemplate` result or pushed `job` params; also accept pushed `getjobtemplate` results after authentication |
| Job | `pre_pow`, exact `height`, opaque numeric/string `job_id`, positive unsigned 128-bit `difficulty`; Swap defaults/validation for `algo=cuckaroo`, `edgebits=29`, `proofsize=32`, `noncebytes=4` |
| Submission | `submit` with original `height`/`job_id`, numeric uint32 `nonce`, sorted 32-integer `pow` array and `edge_bits`; correlate the request ID to its original local generation |
| Outcome | `ok`/`OK` accepted; literal `stale` classified separately; RPC errors rejected. Unknown response IDs cannot acknowledge an outstanding proof |
| Heartbeat | The public-pool handshake enables idle `keepalived` requests and correlated `{"status":"KEEPALIVED"}` results. Micropool does not implement this application heartbeat. |

Optional older job descriptors default to the reviewed Swap values. Unknown or
incompatible graph/proof/nonce parameters fail closed. `pre_pow` is decoded
exactly and retains its pool-supplied nonce8; the client does not replace it or
reinterpret it as a generic Grin header. The worker's uint32 nonce is preserved
on submission. Live work starts at nonce 1 because both pinned pools treat numeric zero as missing.

Numbers are parsed as exact lexemes. Job IDs retain their original JSON number
or string type; opaque strings remain opaque, and heights retain uint64 precision.
Difficulty is checked with Phase 1A's decimal-to-128-bit parser. Fractional or
exponent numeric job/difficulty values are refused instead of rounded. Decimal
strings are accepted for numeric fields because historical JavaScript servers
sometimes stringify wide integers. There is no floating-point target handling.

For the synthetic mock only, `tst_synthetic: true`, `tst_seed`, `tst_nonce` and
reduced `edgebits` describe a deterministic development job. The pre_pow must
match the established synthetic domain/seed exactly. These fields are **test
extensions, not Swap mainnet protocol requirements**. A mainnet-looking job
cannot be relabeled as reduced work by changing its graph size alone.

## Interfaces and lifecycle

Public API: [`tst/stratum.hpp`](../include/tst/stratum.hpp), target `tst_stratum`.
`Protocol` is transport-independent: `connected`, `receive`, `tick`, `submit`,
`disconnected`, `outgoing` and `current` permit deterministic timestamped tests
without any socket. It stores only one active job, bounded pending requests and
bounded outgoing frames. `PoolJob` retains wire identity, height and difficulty,
while its `solver::Job` receives a monotonic local ID/generation.

Authentication precedes work. The reviewed public pool may push a login notice
with a miner-session ID before replying to the original login with a job; the
unmatched notice is ignored and the correlated initial job completes login.
Request IDs remain unique across reconnects. Work is dispatched only after
authentication. Contradictory method/ID pairs, duplicate JSON keys and malformed
result/error bodies are rejected.

A byte-for-byte equivalent job update is a duplicate. Any changed job ID/type,
header bytes, height, difficulty, nonce or graph/provenance creates a new local
generation, even at the same height. The socket runner requests cancellation of
the previous solver worker before starting replacement work. Unsent old candidates
are discarded; candidates must retain their original job/generation/nonce.
Pending old submissions remain correlated: late replies are counted as late,
not assigned to a newer job. Disconnect invalidates work/authentication and marks
unanswered submissions lost. It never blindly resends a potentially accepted
proof after reconnect. A bounded session-level ledger also skips already submitted
nonces for identical pre_pow/graph parameters, preventing a lost acknowledgment
from triggering recomputation and duplicate submission after reauthentication.

The runner uses one cooperative solver worker and advances uint32 nonces
without wraparound. `run_local` accepts synthetic 6–12-bit graphs.
`run_pool` accepts 29-bit Swap jobs and preserves the pool header. The CLI
uses the existing native CUDA solver on device 0. The protocol independently
checks each candidate's cycle and target on the host before serialization.

## Bounds and security

- Offline transport uses literal IPv4 `127.0.0.1`. Live transport takes an IPv4
  address or a DNS name with an IPv4 address. Use it with a trusted LAN pool
  or relay. Both modes require a nonprivileged port and refuse standard
  Swap node ports 19949–19951.
- Frames are at most 16 KiB; partial TCP frames and multiple frames per packet are
  handled. The JSON reader has a 256 KiB fixed arena, at most 16 nested levels,
  1024 values and 64 fields per object. UTF-8 and strict JSON syntax are validated.
- At most 8 outstanding RPC requests, 16 queued outgoing frames and one active
  job. Job IDs/credentials/agent fields are bounded; pre_pow retains Phase 1A's
  safety limit. There is no unbounded response or job history.
- Connect, send and request-response timeouts are bounded. The event loop checks
  cancellation at short I/O intervals. Reconnect delay doubles from the configured
  initial value up to a fixed cap; attempt count is bounded when configured and
  otherwise retries ordinary transient connection failures with bounded backoff.
  The known MicroPool temporary login capacity error `-32508` is a transient
  capacity condition: it does not count as an authentication failure and is
  retried with the same bounded backoff. Live pool duration is unlimited unless
  `--duration-ms`, `--max-graphs` or `--shares` is supplied. Reconnect
  reauthenticates; invalid credentials, incompatible protocol responses and
  permanent configuration errors are not retried indefinitely.
- A finite reconnect limit applies to each configured pool: one initial
  connection plus that many retries. The session moves to the next eligible pool
  after `failover_after` consecutive failures, or sooner when the current pool
  has no retries left, and ends when none is eligible. A rejected pool is not
  used again. A session that completed graphs restores every pool's budget. Under
  the watchdog, an exhausted finite budget ends the session (exit 3) without a
  restart. A hung solver attempt stops the watchdog heartbeat even while pool
  connections keep succeeding.
- Offline defaults: 2-second session, 300 ms connect, 500 ms response, 250–2000 ms
  backoff, two reconnects, one submission outcome, at most four graphs, one MiB
  workspace, 100000 work steps and four candidate slots per graph. Hard caps
  refuse duration above 5 seconds, more than three reconnects, eight graphs,
  four submission outcomes or one MiB workspace. No automatic work on startup.
- Live defaults: no implicit session, graph or share lifetime limit; use
  `--duration-ms`, `--max-graphs` or `--shares` for a bounded run. Defaults are a
  3-second TCP connect timeout, 2-second reply timeout, 250–2000 ms bounded
  backoff and unattended transient reconnect unless a finite `--max-reconnects`
  or config `session.max_reconnects` limit is configured. The session report omits
  login and worker credentials. Use a public receiving address where the pool
  requires one. `--pass` supplies an optional pool worker name or password
  (default `x`).

## Explicit CLI and standalone mock

Build through the existing CMake project (Python standard library for tests/mock):

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build --parallel 1
ctest --test-dir build --output-on-failure
./build/tst-session --help
```

For a manual, short simulation, start the mock in one terminal. It prints its
chosen ephemeral port and exits after a bounded lifetime:

```sh
python3 tools/mock_pool.py --scenario accept --lifetime 10
```

Then explicitly run the client in another terminal with that printed port:

```text
tst-swap-miner --run --port PORT
```

`--duration-ms`, `--max-reconnects`, `--shares`, `--response-timeout-ms`,
`--connect-timeout-ms`, `--max-graphs`, `--cpu-workers N` (release ship build;
1-3, default 3; `--workers` is a deprecated alias), repeated `--pool HOST:PORT`
(ordered primary then backups) and `--pool-failover N` (default 3) provide
bounded controls. A pool switch discards the old job and starts a fresh
login/job; the last backup wraps back to the primary. SIGINT/SIGTERM
request cooperative cancellation. Without arguments/with `--help`, no socket or
solver is started. Use low priority (`nice -n 19` on this shared Linux host).
Do not point the client at the node or any unrelated local service.

`./tst-swap-miner --selftest` (source builds: `tst-session`) verifies the three tracked mainnet fixtures with the
CPU verifier, checks a mutated nonce and edge fail closed, prints the card
(model, compute capability, driver, VRAM, 12 GB admission mode), and runs four
synthetic 29-bit graphs through the release GPU path. It opens no socket and
prints a single stable `TST-SELFTEST v1 result=PASS|FAIL` line; it is an
algorithm self-test, not mainnet validation.

In pool mode the release client supervises the solver in a child process. The
child refreshes a heartbeat after every completed graph; a stale heartbeat
(`--watchdog-timeout-ms`, default 30000, 0 disables) or a nonzero solver-fault
exit restarts the child with exponential backoff (1, 2, 4, ... seconds, capped
at 60 s) and a fresh pool login/job, at most `--watchdog-max-restarts` times
(default 5). `--no-watchdog` disables supervision. Configuration errors
(exit 2) and cancellation are never retried. An in-process CUDA context that
has taken a device-lost or illegal-access error is not reused.

The JSON session report includes `offline: true`, `mainnet_validation: false`,
termination reason, duration, connection attempts/reconnects, authentication/job
counts, verified `solutions`, submissions, accepted/rejected/remote-stale/local-stale/lost/late
counts, protocol errors/timeouts/keepalives and solver graph/workspace counts. The
report and startup log also state `dev_fee_percent: 0`. It contains
no password, raw pool error or wallet identity. `connections` counts attempts,
including refused attempts. Exit 0 means the requested submission **outcomes**
were handled (including explicit rejection); inspect counters for acceptance.
Exit 2 is invalid configuration/internal failure, 3 is a bounded non-success
end such as timeout/auth rejection/disabled mainnet work, and 130 is cancellation.

## Live pool CLI

Build with `-DTST_ENABLE_CUDA=ON` and use the endpoint and login provided by the
pool operator. For example, for a LAN micropool configured on port 14650:

```text
tst-swap-miner --run --pool pool.example:14650 --login WALLET --duration-ms 600000
```

Live JSON events on standard error identify new jobs, queued submissions, and
share outcomes with any pool rejection code and message. The summary goes to
standard output. A pool's `ok` acknowledges a share. For confirmed blocks,
match the submission's height, nonce and PoW hash against the node or use the
pool's block submission receipts.

Optional production surfaces: `--config PATH`, `--profile NAME`,
`--generate-config PATH`, `--validate-config PATH`, `--list-profiles`,
`--list-devices`, `--save-preferences`, `--persist-stats`/`--stats-path PATH`,
`--output auto|human|json`, `--color`, `--unicode`, `--console compact|detailed`,
`--verbosity`, `--event-verbosity`, `--report-interval-ms` and
`--summary-interval-ms` control configuration, terminal output and optional
persistent statistics; `--monitor-port` and `--telemetry-json` expose Observatory
telemetry (and the embedded Observatory 2.0 dashboard/API); optional
`node.*` configuration enables a read-only Swap node JSON-RPC monitor without
changing the mining protocol or requiring MicroPool. `--guardian-dir` and its
sensor/threshold options enable Guardian.
Interactive keyboard controls (`H G E S N T P R ? Q`) are enabled only for
interactive human terminals. See [CONFIGURATION.md](CONFIGURATION.md),
[CONSOLE.md](CONSOLE.md), [STATISTICS.md](STATISTICS.md),
[GUARDIAN.md](GUARDIAN.md) and [OBSERVATORY.md](OBSERVATORY.md). These options do
not change the qualified solver kernels. Their live/Windows qualification
boundaries are recorded in PRODUCTION-HANDOFF.md.

## Validation

Offline socket tests exercise reduced synthetic jobs and the offline mainnet
guard. Protocol tests replay a [recorded micropool exchange](../tests/fixtures/README.md)
and check the public pool's distinct handshake and heartbeat against its pinned
wire format. A historical mainnet proof tests serialization and the live
share-target gate. Live the reference host mining and public pool acceptance remain unverified.

The proof-count cap bounds queued submissions across the entire session,
including lost ones. A test that continues after one lost acknowledgment uses a
two-submission budget; it still verifies that only one proof was transmitted
when the subsequent bounded nonce range contains no new cycles. This is an
at-most-once session policy, not a promise of exactly-once delivery to a pool.

## Production terminal output

Live pool sessions use the timestamped Catppuccin Mocha display when both
stdout and stderr are terminals. With either stream redirected, the default
preserves the existing event stream on stderr and final JSON report on stdout.
Use `--output json` to select that contract explicitly, including with
`--profile-pool`. Use `--output human` to select the display explicitly.

`--color auto|always|never` controls the human display. Auto respects
`NO_COLOR`. `--verbosity quiet|normal|verbose` selects alerts and exit
statistics only, the standard stream, or additional event details.
`--report-interval-ms` defaults to 10000 and accepts 1000–3600000.
The detailed summary prints at the first report after each minute.

The rolling graph rate uses the most recent reporting interval, and the
session rate uses the current worker's cumulative counters. A watchdog restart
starts fresh worker counters. NVIDIA board readings come from the NVML device
that matches the CUDA PCI address. Board energy uses the driver energy counter when available. Otherwise it
integrates measured board power at one-second intervals and labels the result
as an estimate. Unavailable readings and estimates with missing samples
display `N/A`. Graphs per joule uses successive reporting samples.
