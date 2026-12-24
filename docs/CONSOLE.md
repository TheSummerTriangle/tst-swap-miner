<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Mocha console

The human console remains a scrolling, line-oriented stream on stderr; it is
not a mandatory full-screen TUI. It uses the Catppuccin Mocha palette, keeps
JSON/machine output compatible, and only enables keyboard handling when the
session is attached to an interactive terminal with human output.

## Interactive keyboard controls

| Key | Action |
| --- | --- |
| `H` | Overview: the same structured dashboard used by periodic and exit summaries (`Session` / `Performance` over `Shares` / `Connection`, plus one `GPU N · <name>` block per device in multi-GPU runs). Compact mode keeps operator fields; detailed mode adds `Throughput diagnostics` (solver rate/graphs, window, started/completed) and `Job diagnostics` (stale done, discarded, job switches, trim/search/recovery time) below the overview. |
| `G` | GPU health and performance (temperatures, cooling, Guardian protection, graph rate, one board-power reading with its limit, efficiency, utilization and hardware). |
| `E` | Compact operator view with balanced `Session Energy` (consumed board energy, daily estimate, energy cost, electricity rate, coverage) and `GPU N · <name>` (power/limit, average, efficiency, source, device energy where distinct) columns. Single-GPU identical device energy is not repeated; detailed mode retains board/instantaneous/driver/session average/peak/P95/limit power, active/inactive and measured/estimated energy, g/J and g/kWh efficiency, and differing-average diagnostics. |
| `S` | Share statistics (session/worker columns, accepted/rejected/stale/lost counts, submitted/verified, conditional queue/stale-drop/pending, latency, per-device counts, and acceptance percentage with the explicit accepted/(accepted+rejected+stale) denominator; unavailable with no eligible shares). |
| `N` | Network and pool/node/protection statistics (pool state, connections, reconnects/failovers, failures, timeouts, protocol/auth failures, pending submissions and latency; optional Swap node sync/height/target/peers/network/blocks and dynamic block-candidate status/count; Guardian/Watchdog/session state). Uses adaptive double columns; candidate availability is not claimed when the node reports unavailable or error. |
| `T` | Engine and tuning information in Configuration/Runtime columns (selected engine, qualification, profile, layout, CPU workers, fixed tuning, fallback, statistics and history). Recognized-but-unimplemented engines are not listed; one explicit note states that only SCH1-64K is implemented. |
| `A` | Toggle accepted-share notifications (default off). |
| `J` | Toggle new-job notifications (default off). |
| `V` | Cycle console verbosity: quiet → normal → verbose. |
| `C` | Toggle compact/detailed display. |
| `P` | Pause mining through the supervisor/Guardian control path. |
| `R` | Resume operator-paused mining; never overrides thermal or another safety pause. |
| `?` | Categorized command help (Panels, Console, Session) with case-insensitive bindings and `Unavailable` state for Pause/Resume without watchdog supervision. |
| `Q` | Graceful shutdown (same cancellation/cleanup path as SIGINT/SIGTERM, exit code 130). |

Keys are case-insensitive. Arrow keys and ANSI/SS3 escape sequences are ignored
without triggering commands. Panels are emitted as timestamped scrolling blocks
through the existing display queue; they do not take over the terminal.

### Enabling and disabling

Keyboard input is enabled only when all of these hold:

- output is the human console (`--output auto` on terminals, or `--output human`),
- stdin, stdout and stderr are interactive terminals,
- the process is not the internal supervised worker child.

It is automatically disabled for `--output json`, redirected/piped streams,
scripts, CI, and noninteractive input. In supervised human runs the parent owns
the controls; the child worker never reads the keyboard. The reader thread uses
nonblocking POSIX `termios` cbreak mode + `poll`/`read`, or the Windows Console
input API (`GetNumberOfConsoleInputEvents` / `ReadConsoleInputW`) so it works
through SSH, tmux and native consoles without blocking the mining hot path.

The terminal mode is restored by RAII on normal exit, `Q`, SIGINT/SIGTERM and
exception unwinding. The CPU PTY regression asserts raw/cbreak mode while
running and exact restoration afterwards, including interruption.

### Pause/resume authority and safety

`P` and `R` do not create a competing control authority:

- With Guardian enabled, `P` creates the existing session `pause` marker in the
  announced Guardian directory and `R` removes it. Guardian evaluates thermal
  cutoff, cooling hysteresis, missing-sensor pauses and driver loss first; its
  `manual` marker is applied only when the safety result is `run`. Removing the
  marker therefore cannot override a thermal, sensor or stop protection.
- Without Guardian but with the watchdog supervisor, the console toggles a
  supervisor gate (`operator_pause`) that wraps any existing gate. A supervisor
  pause stops the worker gracefully, closes its pool connection and starts a
  fresh worker attempt only after resume; restart budgets and backoff remain in
  force.
- Without watchdog supervision, `P`/`R` are unavailable and the console emits a
  warning instead of pretending to pause an in-process worker. Startup warns
  that pause/resume requires supervision.

## Multi-device-ready display

The console consumes `observatory::Snapshot` as the authoritative telemetry
model. `Display::stats` accepts N device samples and renders:

- per-device stable identity (ID/PCI or backend-local id), display name,
  architecture, engine, layout, state and Guardian protection state;
- per-device rolling and session graph rates;
- aggregate rolling and session graph rates, total measured power, and aggregate
  efficiency when all contributing measurements are available;
- per-device temperatures (core/hotspot/memory), power, utilization, core/memory
  clocks and VRAM usage;
- per-device efficiency and optional per-device accepted/rejected/stale share
  counters, plus aggregate share counters;
- active, paused, unavailable, recovering and quarantined states;
- stable ordering by stable device id/PCI (stable sort preserves ties).

Missing measurements remain `N/A` and stale telemetry is labeled `(stale)` or
`unavailable(stale)`; they are never replaced by zero. Aggregate efficiency is
unavailable when any required per-device rate or power reading is missing.

The console panels also surface Observatory 2.0's node status, pool integration
boundary and block semantics from the authoritative snapshot envelope. See
[OBSERVATORY-2.md](OBSERVATORY-2.md) and [MICROPOOL-NODE.md](MICROPOOL-NODE.md).

The Observatory JSON model adds additive `devices[]` fields (`engine`, `state`,
`guardian_state`, `guardian_reason`, `sampled_unix_ms`, per-device rates and
optional `shares`), while existing v1 fields keep their semantics. The CPU
regression constructs simulated 1, 2, 4 and 8-device snapshots, including
missing and stale readings, to verify the renderer. Linux `multi_gpu` and
explicit device selection now feed the live Constellation C3 supervisor path
(per-device rows, per-device Guardian state, per-PCI board-energy samples and
aggregate presentation); physical multi-GPU qualification remains pending and
Native Windows Constellation multi-device execution is implemented and process-qualified in C4; physical multi-GPU qualification remains pending.

See [simulated-4-device.txt](../examples/console/simulated-4-device.txt) for a
generated simulated example (sensor values are synthetic).



## Mocha 2.2 output grammar

Mocha 2.2 keeps the console scrolling and line-oriented. Routine output is a
short event/GPU stream; a readable session block replaces the wide table every
summary interval (default 3 minutes) and on exit. Accepted-share and new-job
lines are off by default; `A`/`J` enable them, and the choice is persisted.
Rejected/stale shares, connection changes, Guardian/watchdog events, faults and
explicit block-candidate events always remain visible.

Every interactive surface uses one shared Catppuccin line/panel renderer. Panels
are labels and semantic values, not wide `key=value` strings, and are designed
for roughly 40–60 columns with graceful ASCII/colorless fallbacks.

```text
13:14:00  ACCEPT   #454 · 11 ms
13:14:05  GPU 0    RTX 3080  15.68 g/s | 341 W | 61 C | 0.046 g/J
13:14:08  JOB      Height 16284342 | Diff 1

── TST Swap Miner · Mining ───────────────────────────────────────────────────
── Session ───────────────────────────────  ── Performance ─────────────────────
  Uptime         05:08:07                    Current rate   13.88 g/s
  Device         RTX 3080                    Average rate   13.74 g/s
  Engine         SCH1-64K                    Graphs         253,982
  Layout         12G                         Efficiency     0.057 g/J
  Guardian       Armed                       Power          261 W
  Core           46°C                        Energy         1234.67 Wh
  VRAM           76°C                        Fan            86%

── Shares ────────────────────────────────  ── Connection ──────────────────────
  Accepted       7965                        Pool           Connected
  Rejected       0                           Endpoint       pool.example:14650
  Stale          0                           Worker         atlas
──────────────────────────────────────────────────────────────────────────────
```

The same layout is used for periodic summaries and on exit, and mirrors
MicroPool's overview geometry. The illustrative values are not fixture data.
The shared palette, column widths and event contract are in
[TST-UI-001-MOCHA-DESIGN.md](TST-UI-001-MOCHA-DESIGN.md).

Design rules:

- Values and states carry colour: rates blue, power and energy peach, efficiency
  and fan readings teal, accepted shares green, rejected shares red, failures
  red, warnings yellow, branding/headings mauve, labels/timestamps/separators
  overlay.
- GPU names are shortened only from vendor prefixes (`NVIDIA GeForce RTX 3080`
  becomes `RTX 3080`), never to a PCI address or a meaningless fragment.
- A single-GPU summary has seven upper rows in each column and three lower rows
  in each column, with `Shares` and `Connection` aligned on the same row.
  Multi-GPU keeps the same aggregate dashboard and adds one `GPU N · <name>`
  block per device with per-device state, Guardian, temperatures, fan, shares,
  rates, graphs, efficiency, power and energy. Per-device Guardian conditions
  are never hidden to satisfy symmetry.
- Temperature colors follow the applicable Guardian limits and actual telemetry
  availability: red at/above the configured limit, yellow inside the configured
  hysteresis warning band, green below it; unavailable sensors show explicit
  yellow `N/A`. With Guardian disabled or no applicable limit, readings remain
  neutral body text. These are not arbitrary universal temperature bands.
- Routine lines select their layout from terminal width, never from fluctuating
  telemetry availability, and continuation lines indent without repeating the
  timestamp. At 48+ columns the layout uses fixed metric groups; 100+ columns
  add the session average where permitted, while narrower terminals stack
  deterministic groups. ASCII and colorless fallbacks use `|`, `-`, `C` and no
  ANSI bytes.
- Unavailable routine measurements are explicit (`Rate N/A`, `Power N/A`,
  `Core N/A`, `VRAM N/A`, `Fan N/A`, `Eff N/A`, `avg N/A`) and are never replaced
  by zero; genuine zero readings remain visible. Stale device state is labelled.
- Compact routine rows show timestamp, GPU identity, graph rate, labelled `Core`
  and `VRAM` temperatures, fan and non-active state; they omit
  wattage, efficiency and session average. Detailed mode retains power,
  efficiency and average where width permits. Multi-GPU routine output preserves
  per-device attribution and an `ALL` aggregate row.
- The summary `Energy` row reports GPU board energy separately from total system
  electricity. Estimated board energy is labelled `estimated`; mixed sources
  are labelled `mixed`; partial historical coverage is labelled
  `partial (N/M GPUs)` in yellow. Unavailable energy remains `N/A`.

### Interactive panels

Representative synthetic 100-column GPU panel. Press `E` to see the detailed power measurements and energy coverage.

```text
── GPU 0 · RTX 3080 ────────────────────────────────────────────────────────────────────────────────
  Ampere · SCH1-64K · 12G
  Mining · Guardian Armed

── Thermals and cooling ─────────────────────────  ── Performance ──────────────────────────────────
  Core           60°C                                Graph rate     15.68 g/s
  VRAM junction  88°C                                Utilization    100%
  Hotspot        72°C                                Board power    342 W / 350 W limit
  Fan 1          95%  1890 RPM                       Efficiency     0.046 g/J
  Fan 2          98%  2923 RPM
  Fan policy     Manual

── Protection ───────────────────────────────────  ── Hardware ─────────────────────────────────────
  Guard core     80°C                                VRAM used      8.8 / 12.0 GiB
  Driver limit   93°C                                Core clock     1815 MHz
  Driver VRAM    105°C                               Memory clock   9601 MHz
  Throttling     Power

  NVML active · Aurel active
  E  Energy and power details

────────────────────────────────────────────────────────────────────────────────────────────────────
```

`H` performance, `G` GPU details, `E` energy, `S` shares, `N` network/pool/node,
`T` engine/tuning and `?` help all share the same header rules, label alignment,
semantic colour and footer. Multi-GPU panels repeat one device block per card.
At narrow widths fields stack; at wider widths panels stay deliberately compact
rather than expanding into a wall of text.

### Notification and display toggles

- `A` — accepted shares: off by default; confirmation appears immediately.
- `J` — new jobs: off by default; confirmation appears immediately.
- `V` — verbosity: quiet/normal/verbose; cycles both console statistics and
  significant event detail.
- `C` — compact/detailed display.

Toggles write `preferences.json` through the existing atomic preferences path
and are propagated to the supervised worker through a bounded local console
state file. Telemetry, accepted/rejected counters, persistent statistics and
Observatory history are never filtered by these display settings.

Generated previews for every panel at 40/60/80 columns, ANSI/ASCII/colorless
modes, events, notifications and single/multi-GPU layouts are in
[CONSOLE-PREVIEW.md](CONSOLE-PREVIEW.md), including an HTML preview and raw
`.ansi` files.

## Console quality-of-life controls

- `console.output`: `auto` selects the human console only when stdout and stderr
  are terminals; `human` forces it; `json` keeps legacy stderr events/final JSON.
  Human mode, including explicit-device and multi-GPU Constellation sessions,
  presents structured protocol events only and never prints raw protocol JSON
  lines; rejected and stale shares, connection/reconnect, Guardian, watchdog and
  fault events remain visible under the notification filters.
- `console.compact`: true (default) shows compact per-device routine rows
  (timestamp, identity, rate, core and VRAM junction temperature, fan, state),
  the shared structured session dashboard and a compact `ALL` aggregate row for
  multi-GPU runs. Press `G` for full GPU details or `C` to toggle detailed
  routine rows with power, efficiency and session average. `false` selects
  detailed mode.
- `console.accepted_notifications` / `console.job_notifications`: default
  `false`; equivalent to `A`/`J` (also in Constellation human mode) and
  persisted in preferences.
- `console.report_interval_ms` (1000–3600000): telemetry sampling/publication and
  detailed table cadence.
- `console.summary_interval_ms` (1000–3600000): long-form summary cadence. A
  graceful exit always prints the structured session dashboard under
  `TST Swap Miner · EXIT · <reason>` with final uptime, device/engine/layout,
  Guardian/temperature, rates, graphs, efficiency, power/energy, fan, shares
  and connection; multi-GPU adds per-device blocks.
- `logging.event_verbosity` / `--event-verbosity`: `quiet` shows reject/stale and
  control warnings while suppressing accepted/job chatter; `normal` shows the
  standard event stream; `verbose` adds raw event detail. `--verbosity` remains
  a legacy override for both console statistics and events.
- Startup configuration summary: profile, config path, redacted credentials,
  effective limits, Guardian/Observatory/statistics mode and console settings.
  Passwords are never printed; login/password fields appear as `<redacted>`.
- Startup warnings are emitted for corrupted preferences, recovered corrupt
  statistics, stale preferred profiles, and unavailable pause/resume without
  supervision. Unsupported requested capabilities fail validation with an
  explicit error before mining starts.

## Terminal width, color and Unicode fallbacks

- Width is read from `COLUMNS` (20–1000) when set, otherwise the terminal
  window size, with an 80-column fallback. Lines wrap to the available width
  including timestamp/badge prefixes. At narrow widths (for example 32 columns)
  per-device rows become stacked label/value lines; all output lines stay within
  the width.
- `color auto` respects `NO_COLOR`, `TERM=dumb`, non-terminal streams and
  Windows virtual-terminal enablement; `always`/`never` force the choice.
- `unicode auto` enables UTF-8 glyphs only when a terminal/locale indicates
  support; `always`/`never` override it. `never` produces pure ASCII (the
  regression checks no bytes >= 128). Unicode clipping uses an ellipsis only in
  Unicode mode; ASCII fallback uses `.`/`...`.
- All styles use the shared Catppuccin Mocha palette (`mauve`, `lavender`,
  `green`, `yellow`, `red`, `peach`, `sky`, `overlay`, etc.).

## Panel refinements

The panel refinement pass keeps every panel in the same scrolling, line-oriented
renderer and preserves the R2 GPU-health layout. Shared primitives gained
ANSI-aware visible width/clipping and a span-preserving word/column wrapper so
every panel uses the same 13-column label grid, adaptive columns and semantic
colors.

- `H` separates Session and Current window/Shares on wide terminals and keeps
  per-GPU rolling/average/current-job/utilization sections for multi-GPU runs.
  Missing counters are omitted rather than fabricated. Compact mode keeps
  operator fields and hides solver-rate/graph, started/completed and
  job-switch timing detail; detailed mode retains them.
- `E` compact mode presents a balanced `Session Energy` / `GPU 0 · RTX 3080`
  layout: consumed/daily/energy-cost/electricity/coverage on the left and
  power/limit, average, efficiency, source and (when needed) device energy on
  the right. Identical single-GPU device energy is not repeated. Detailed mode
  retains board/instantaneous/driver/session average/observed peak/P95/power
  limit, measured/estimated/active/inactive energy, graphs/kJ, J/graph, dual g/J
  and g/kWh efficiency, daily projection and cost; the legacy `Yield` label is
  gone. Board energy is explicitly not total system electricity, and differing
  session/device average-power windows are still reported without silent
  reconciliation. Currency uses concise two-decimal `$` formatting for USD.
- `S` shows Session and Worker columns at 60+ columns with a documented
  acceptance denominator; zero rejected/stale/lost values use neutral color
  while nonzero counts are highlighted. `Accepted shares are pool shares, not
  confirmed blocks` remains explicit.
- `N` shows Pool/Node and Protection/Session columns at 84+ columns. Candidate
  counts are rendered only when the node reports them available; unavailable or
  error status keeps the unavailable footer. No credentials or tokens are
  rendered.
- `T` removes the recognized-but-unavailable engine list and presents compact
  Configuration/Runtime columns with one implementation-boundary note.
- `?` groups Panels, Console and Session shortcuts in two columns on wide
  terminals. Pause and Resume are marked `Unavailable` when the session is not
  watchdog-supervised, and help states that resume never overrides thermal or
  safety pauses.
- Whole-console startup Settings wraps under its label on narrow terminals, and
  startup failure causes/recommendations wrap with aligned continuation indents
  while preserving the existing `STARTUP FAILED`/`SESSION STOPPED` tokens.

Before/after synthetic previews are in
[MOCHA-009-PREVIEWS.md](MOCHA-009-PREVIEWS.md). Regenerate the after column
with:

```sh
python3 tests/collect_mocha009_previews.py build/tst-console-display-tests docs/MOCHA-009-PREVIEWS.md
```

## Qualification boundary

CPU-only tests cover keyboard decoding/stand-in dispatch, PTY keyboard controls,
pause/resume through the supervisor, thermal pause precedence, redirected/JSON
keyboard disable, terminal restoration, narrow widths, simulated 1/2/4/8-device
rendering, missing/stale telemetry and panels. Native Windows console behavior,
real multi-GPU aggregation, physical sensor values and live overhead remain
unqualified and require target-system operator tests as described in
MOCHA-CONSOLE-2.md.

## Mocha 2.3 setup and diagnostics surfaces

The first-run `--setup` wizard and the `--diagnostics` report reuse the same
Catppuccin primitives as the mining console: semantic spans, aligned
label/value fields, rules, word wrapping and terminal-aware fallbacks. They are
not a separate TUI stack and do not require `ncurses` or a new dependency.

- Setup screens are compact (40-60 columns where practical), support
  ANSI/ASCII/colorless output and render at narrow widths through `COLUMNS` or
  the terminal window size.
- Diagnostics uses grouped sections with state colors (`ok`, `warn`, `error`)
  and wraps long device or recommendation values instead of clipping them.
- Both surfaces omit unavailable data rather than inventing values. Diagnostics
  never starts a session or opens a listener; setup starts mining only through
  its explicit **Save and start mining** action (see
  [the two-screen wizard](MOCHA-006-WIZARD.md)).

Rendered previews: [docs/previews/mocha-2.3.html](previews/mocha-2.3.html).


## Presentation refinements

See the [Starlight console presentation record](MOCHA-003-STARLIGHT.md) for the presentation-only
refinement pass over the frozen release candidate.

- Routine lines preserve the timestamp at 32/40 columns and never end in a
  dangling separator; compact mode keeps individual GPU rows plus the aggregate
  summary instead of replacing per-device output.
- The `G` panel groups Thermals and cooling, Protection, Performance and Hardware with
  13-column compact label alignment. Optional additive fan fields render when
  supplied; no new sensor query was added.
- Panels share the same compact labels, semantic colors, missing-value wording
  and ASCII/colorless behavior across `H/G/E/S/N/T/?`.
- Startup summary is structured into Profile, Engine, GPU, Driver, Physical,
  State (Guardian/Observatory/Aurel), Pool and Settings fields while preserving
  the redacted `profile:`/`login=`/`password=` tokens.
- Shutdown summary uses the same structured dashboard as the periodic summary,
  reports partial GPU board-energy coverage explicitly, and retains rate,
  temperature, efficiency, shares, power and board energy.
- Setup and diagnostics distinguish unavailable/unsupported drivers from
  compatible-but-physically-unqualified states, stack fields at narrow widths,
  disclose unavailable autotuning/Aurel boundaries, and keep Windows multi-GPU
  marked experimental/unqualified.
