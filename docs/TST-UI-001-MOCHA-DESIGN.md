<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# TST-UI-001 — Unified Mocha design specification

This specification is shared by **TST Swap Miner R3** and **TST Swap
MicroPool R4**. It documents the existing Mocha identity already used by both
products and the TST-UI-001 presentation refinements. It is a rendering
contract only. Solver algorithms, mining protocol, consensus and proof
validation, daemon synchronization predicates, submission and reconciliation
scheduling, persistence schemas, Guardian safety policy and recovery logic are
unchanged.

## 1. Identity and palette

Both products use the established TST text mark and the **Catppuccin Mocha**
palette. Truecolor spans use `\033[38;2;R;G;Bm…\033[0m`; the terminal theme
background is `#1e1e2e`. Existing ANSI, ASCII and colorless behavior is
preserved.

| Role | Mocha token | RGB | ANSI SGR payload | Hex |
|---|---|---|---|---|
| Accent, branding, product title, event category | Mauve | 203;166;247 | `38;2;203;166;247` | `#cba6f7` |
| Successful outcomes, healthy states | Green | 166;227;161 | `38;2;166;227;161` | `#a6e3a1` |
| Temporary conditions, caution, pending | Yellow | 249;226;175 | `38;2;249;226;175` | `#f9e2af` |
| Genuine failures, serious deviations | Red | 243;139;168 | `38;2;243;139;168` | `#f38ba8` |
| Performance rates and calculated estimates | Blue | 137;180;250 | `38;2;137;180;250` | `#89b4fa` |
| Network metrics, efficiency, fan readings | Teal | 148;226;213 | `38;2;148;226;213` | `#94e2d5` |
| Power and energy | Peach | 250;179;135 | `38;2;250;179;135` | `#fab387` |
| Body values | Text | 205;214;244 | `38;2;205;214;244` | `#cdd6f4` |
| Timestamps, labels, separators, metadata | Overlay | 147;153;178 | `38;2;147;153;178` | `#9399b2` |
| Supporting metadata / table header | Subtext | 166;173;200 | `38;2;166;173;200` | `#a6adc8` |
| Rules and dividers | Surface | 69;71;90 | `38;2;69;71;90` | `#45475a` |
| Product wordmark / aggregate marker | Blue / Lavender | 137;180;250 / 180;190;254 | `38;2;137;180;250` / `38;2;180;190;254` | `#89b4fa` / `#b4befe` |

Colors always carry meaning in addition to text; no status is communicated by
color alone.

## 2. Logo and startup typography

- Both products start with the same three-row geometric **TST** text mark in
  Mocha blue (`▀▀█▀▀ █▀▀▀  ▀▀█▀▀`, `  █   ▀▀▀▀█   █  `,
  `  ▀    ▀▀▀▀   ▀  `). It is shown once per startup, never repeated in summaries.
- Wide Unicode terminals show the mark beside the product name, version and
  session state. Narrow or ASCII terminals use the plain product line.
- Startup metadata uses `product · version · console mode/version · starting`
  with the product name in blue, version and console name in overlay, and
  separators in surface.
- Miner startup fields use one aligned label column:
  `Profile`, `Engine`, `GPU`, `Driver`, `Physical`, `Guardian`, `Observatory`,
  `Aurel`, `Pool`, `Mining`, then `Settings` and any warnings. Check glyphs are
  green `✓`, pending `…`/sapphire, warning `!`/yellow, failure `✗`/red and
  disabled `–`/overlay. The long historical configuration sentence is split
  into these fields; redacted `login=…`/`password=…` tokens are preserved.
- MicroPool startup shows the same mark and product typography, with mode
  (`MOCK`, `LIVE-ISOLATED`, `MAINNET`) colored by state, followed by the
  overview dashboard. Launcher preambles are not printed by the console.

## 3. Headers, rules and section headings

- The top rule is a full-width rule with `TST Swap Miner · <state>` or
  `TST Swap MicroPool · <mode> · <state>`. The product title is mauve; state is
  semantic (green healthy/running, yellow caution/pending, red failure/paused).
- Miner summary states are `Mining` (green) during a session, and `EXIT`
  (overlay, or red for failure-like reasons) with the reason appended on exit.
- MicroPool states are `Running` (green), `RECOVERING` (yellow), `PAUSED` (red)
  and `Stopped` (overlay); the mode token uses green for mainnet, peach for
  live-isolated and yellow for mock.
- Section headings use a rule (`── Heading ─────`) in overlay within each column.
  Device headers use the same rule style with `GPU N · <name>` in mauve.
- All rules use `─` in Unicode mode and `-` in ASCII mode; horizontal rules are
  full column width and never expand beyond the requested terminal width.
- A subtle blank line separates a summary's upper dashboard from its lower
  Shares/Connection (or Shares/Blocks) sections. No other filler rows are added
  in ordinary operation.

## 4. Shared dashboard geometry

Every periodic summary, shutdown summary and MicroPool overview uses the same
grid:

- At **80 columns and wider**, two columns are joined with a **2-column gutter**:
  `left_width = (width - 2) / 2`, `right_width = width - 2 - left_width`.
  Columns are not stretched to consume spare width on wider terminals.
- Below 80 columns, the same sections stack in reading order (Session,
  Performance, Shares, Connection / Pool, Performance, Shares, Blocks).
- Field rows begin with `2` leading spaces, a label padded to a `13`-character
  label column, `2` spaces, then the value. A section may widen the label
  column only when a longer label in that section requires it; continuation
  rows use the same value column.
- Values are left-aligned. Fields are never padded to fill a column.
- **Miner single-GPU summary**: seven upper rows in each column:
  - `Session`: `Uptime`, `Device`, `Engine`, `Layout`, `Guardian`, `Core`, `VRAM`
  - `Performance`: `Current rate`, `Average rate`, `Graphs`, `Efficiency`,
    `Power`, `Energy`, `Fan`
  - Lower left `Shares`: `Accepted`, `Rejected`, `Stale`
  - Lower right `Connection`: `Pool`, `Endpoint`, `Worker`
- **MicroPool overview**: seven upper rows in each column:
  - `Pool`: `Uptime`, `Workers`, `Endpoint`, `Node`, `Height`, `Difficulty`,
    `Persistence`
  - `Performance`: `Effective rate`, `Rolling rate`, `Network rate`,
    `Time to find`, `Block reward`, `Est. gross/day`, `Block effort`
  - Lower left `Shares`: `Accepted`, `Rejected`, `Stale`
  - Lower right `Blocks`: `Confirmed`, `Matured`, `Orphaned`
- In both products the upper `Shares` and `Blocks`/`Connection` headings start on
  the same row. The previous extra blank rows beneath MicroPool `Persistence`
  are gone.
- Unavailable values remain explicit (`N/A`, `Disabled`, `Not attached`,
  `Telemetry unavailable`) and are never replaced by zero.
- Miner multi-GPU summaries keep the same aggregate seven-row dashboard followed
  by one `GPU N · <name>` block per device. Each device block shows `State`,
  `Guardian`, `Core`, `VRAM`, `Fan` and per-device share counters on the left,
  and `Current rate`, `Average rate`, `Graphs`, `Efficiency`, `Power`, `Energy`
  on the right. Per-device Guardian state and reason are never collapsed into
  the aggregate to force symmetry.

## 5. Number, unit and timestamp formatting

| Quantity | Format | Color |
|---|---|---|
| Timestamps | Local `HH:MM:SS` | Overlay |
| Uptime | `Uptime` followed by `HH:MM:SS` | Value text/overlay |
| Graph rates | 2 decimals, `g/s` | Blue |
| Network rates | 3 decimals `g/s` below 1000, otherwise 1 decimal `k g/s`, `M g/s`, `G g/s` | Teal |
| Graph totals / large counters | Comma grouping when `>= 10,000`; counts below 10,000 remain plain | Text |
| Share counts | Exact grouped counts when `>= 10,000`; zero counts are neutral overlay | Green accepted, red rejected, yellow stale |
| Efficiency | 3 decimals, `g/J` (panels may show `g/kWh`) | Teal |
| Power | 0 decimals `W`, or 2 decimals `kW` at `>= 1000 W` | Peach |
| Energy | 2 decimals `Wh`; provenance suffix `estimated`, `mixed` or `partial (N/M GPUs)` when applicable | Peach value, yellow provenance |
| Temperatures | 0 decimals, `°C` (` C` ASCII) | Threshold-derived, see §6 |
| Fan | 0 decimals, `%` (RPM in detail panels) | Teal |
| Block effort | Rounded integer percent; ratios under 0.5% show `<1%` | `<100%` green, `100–200%` yellow, `>200%` red, unknown overlay |
| Spans/times | Seconds `m s`, durations `Xm Ys`, `Xh Ym`; block ages preserve exact `ms` below one second | Overlay or semantic |
| Chain heights, difficulty, ports | Exact digits, no grouping | Height sync-derived; difficulty teal |
| Block hash in event line | Up to 16 hex characters plus `…` (`...` ASCII), capped at 17 visible cells; shrinks only when needed to fit narrow terminals | Overlay |
| Block event age | `age Nms` below 1000 ms, then `Ns`, `Nm`, `Nh`, `Nd` | Overlay |
| Retries | `1 retry`, `N retries`, aligned in a reserved column | Yellow |

## 6. Semantic state colors

### 6.1 Outcomes and states

- Green: accepted shares, confirmed/matured blocks, healthy persistence,
  synchronized node, armed Guardian, connected pool, active worker.
- Yellow: pending reconciliation/eligibility, stale/failed-transfer caution,
  partial/estimated energy, Guardian out-of-band warning band, slightly-behind
  node, unavailable optional telemetry.
- Red: rejected/orphaned blocks, genuine failures, failed integrity/commits,
  paused safety state, unavailable node/permission errors, substantively-behind
  node.
- Blue: performance rates and calculated estimates (current/average/effective,
  network-independent estimates, daily gross estimate).
- Teal: network metrics (network rate, difficulty, nettype, RPC/latency where
  applicable), efficiency, fan readings and console notifications.
- Peach: power and energy values; mainnet mode accent on MicroPool.
- Mauve: product branding, GPU/device headings and event category labels.
- Overlay/gray: labels, timestamps, separators, table headers, neutral zeros and
  unknown/unavailable values where not a warning.

### 6.2 MicroPool block effort

Effort colors are applied independently to the current and average values in
`Block effort` and in the detailed `N` panel. They describe statistical mining
effort (share work relative to network difficulty), not application faults:

- ratio `< 1.0` (`< 100%`): green
- `1.0 <= ratio <= 2.0` (`100%` through `200%` inclusive): yellow
- ratio `> 2.0` (`> 200%`): red
- missing/invalid/unknown: muted overlay `N/A`

Thresholds use the underlying ratio, not the rounded display percentage. Effort
calculation and round tracking are unchanged.

### 6.3 MicroPool block height synchronization color

The shade of the displayed network height reflects the authoritative daemon
synchronization status already present in telemetry. It never changes admission,
tip authority or validation:

- **Green**: daemon present, connected, not offline and authoritatively
  `synchronized`.
- **Reliably slightly behind — yellow**: connected, not offline, fresh status,
  not synchronized, positive `target_height`, and `target_height - observed_height`
  is `1..5` blocks (`kSlightlyBehindHeightBlocks = 5`).
- **Reliably substantially behind — red**: same reliable conditions but the
  distance is greater than 5 blocks.
- **Neutral overlay**: synchronization/distance is not reliably known. This
  includes no daemon, disconnected/offline, stale status, missing heights,
  `observed_height >= target_height` while not synchronized, and
  **`target_height = 0` while not synchronized**.
- `target_height = 0` is green only when the authoritative `synchronized` flag is
  true (the daemon's single-node/peer rule); it is never interpreted as a
  positive behind distance.
- The same presentation helper is used by the overview `Height` row and the
  network panel height fields. The ownership is presentation-only.

### 6.4 Temperature colors and Guardian thresholds

Temperature colors are derived from the applicable configured Guardian limits
and actual telemetry availability, never from arbitrary universal bands:

- Unavailable/invalid sensor: explicit `N/A` in yellow; the value is not zero.
- If an applicable Guardian threshold is configured for that metric:
  - value at or above the threshold: red
  - within the Guardian hysteresis warning band below the threshold (default
    5 °C, configured `guardian_hysteresis_c`): yellow
  - below the warning band: green
- If Guardian is disabled or the metric has no configured applicable threshold,
  available readings remain neutral body text. Driver thresholds remain labeled
  separately in the GPU panel and are not silently substituted as Guardian
  thresholds.
- Core uses the Guardian core limit; hotspot uses the hotspot limit; direct
  memory uses the memory limit; VRAM junction uses the effective VRAM-junction
  limit (configured or automatic 95 °C when armed). Missing sensors are reported
  explicitly and never hide an active Guardian condition.

## 7. Event formatting

- Scrolling events use `HH:MM:SS` in overlay, two spaces, an 8-character label
  column, two spaces, then semantic spans matching TST Swap Miner.
- Continuation lines indent to the value column and do not repeat timestamps.
- Accepted/job notifications remain opt-in; rejected/stale shares, block
  lifecycle changes, network changes, Guardian/watchdog events and warnings stay
  visible according to the existing verbosity rules.
- **MicroPool BLOCK lines** use a compact `HH:MM:SS  BLOCK  ` prefix (five-letter
  label plus two-space gutter) and aligned columns:
  `height(8+)  outcome(18+)  hash(≤17, narrow-fit)  age(9)  retry(10)`.
  The height, outcome, hash and age column starts stay fixed across lifecycle
  events; the retry column is preserved and aligned when present.
  - Examples (width 100):
    `HH:MM:SS  BLOCK  16322294  Daemon accepted     1dc8f007b3da26b6…  age 176ms`
    `HH:MM:SS  BLOCK  16322294  ✓ 1 confirmation    1dc8f007b3da26b6…  age 1s`
  - Outcome wording avoids duplicate confirmation wording (`✓ 1 confirmation`,
    not `✓ Confirmed · 1 confirmation`). Matured keeps its confirmation count;
    restored/maturity-revoked wording remains explicit.
  - Exact millisecond ages below one second are preserved (`176ms`, `109ms`).
  - Optional retry counts, missing-hash alignment and eligibility-failure
    warnings are preserved; fields are not stretched to fill the terminal.

## 8. Startup, periodic and shutdown presentation

- Startup is logo-first. The screen is emitted before solver initialization or
  Guardian waiting. Machine-readable JSON output is unchanged and carries no
  ANSI/human text.
- Periodic summaries are rendered from the same dashboard formatter at the
  configured interval. Miner uses `TST Swap Miner · Mining`; MicroPool uses its
  overview rule with mode and `Running`.
- Graceful Miner exit renders the same structured dashboard under
  `TST Swap Miner · EXIT · <reason>` with final counters, energy and device
  state; a failure reason is red, a normal reason is neutral.
- A stopped MicroPool final snapshot renders the overview with state `Stopped`
  and the last valid counters; standalone monitor quit prints
  `Monitor closed; pool continues`, while integrated launch help states that
  quitting stops the owned pool. No standalone monitor action stops a pool.
- Existing help text, keyboard controls, preferences, window titles and
  integrated-versus-standalone shutdown help remain unchanged.

## 9. Width and fallback behavior

- Supported gallery and regression widths: **80, 100, 120 columns**. All
  layouts also stay within narrower widths by stacking or wrapping without
  exceeding the width.
- Two-column mode begins at 80 columns. At 100 and 120 columns, column width
  grows evenly and values keep their natural lengths; hash columns cap at 17
  visible cells instead of stretching.
- At 80 columns a BLOCK event hash shrinks to 9 hex digits plus ellipsis
  (10 visible cells) so height, outcome, age and retry columns still fit.
- `--unicode never`/ASCII mode replaces box/glyph characters (`─`, `·`, `…`,
  `✓`, `°`) with `-`, `|`, `...`, `[ok]`, ` deg`, etc., and emits no bytes >= 128.
- `NO_COLOR`, `TERM=dumb`, non-terminal streams and Windows virtual-terminal
  handling continue to disable color as before. `--color always`/`never` remain
  explicit overrides.

## 10. Presentation-only boundary

TST-UI-001 changes console rendering, startup-summary metadata copy and tests
only. It does not modify solver algorithms, mining protocol, consensus or proof
validation, daemon synchronization admission, chain authority, block validation,
submission/reconciliation scheduling, persistence/database schemas, Guardian
safety policy or recovery logic. Telemetry is reused from existing sources; the
only added display fields are presentation copies of already-effective Guardian
thresholds/hysteresis so temperature colors use the configured policy.

## 11. TST-UI-001R1 secondary-panel refinements

The owner approved the Unified Mocha direction and requested a final
secondary-panel refinement. This section extends the same geometry and palette
to the compact Energy and Network panels and records the whole-panel review.

### 11.1 Miner compact Energy panel

Normal compact `E` is a balanced two-column operator view (two columns at 80+
columns, stacked below 80):

```text
── Session Energy ──────────────  ── GPU 0 · RTX 3080 ──────────
  Consumed       9.89 kWh           Power          261 / 262 W
  Daily est.     5.77 kWh           Average        241 W
  Energy cost    $1.29              Efficiency     0.057 g/J
  Electricity    $0.13/kWh          Source         Driver counter
  Coverage       Complete           Device energy  9.89 kWh
```

- `Session Energy` rows: `Consumed` (covered GPU board energy), `Daily est.`,
  `Energy cost` (green when complete, yellow when partial/unavailable),
  `Electricity` (concise two-decimal currency rate), `Coverage`
  (Complete green, Partial yellow, unavailable muted overlay).
- `GPU N · <name>` rows: `Power` (`actual / limit W`, falling back to actual
  when no limit), `Average` (session/rolling average power), `Efficiency`
  (`g/J`, teal), `Source` (Driver counter green; estimated/integrated/mixed
  yellow; unknown/unavailable muted), and `Device energy`.
- Single GPU: when the device `board_energy_joules` equals the session total
  (within 1 J), `Device energy` is omitted so the same value is not repeated.
  If device energy differs it is shown; multi-GPU always shows each device's
  energy with explicit attribution.
- Missing power/energy values remain explicit `N/A` (yellow caution) and are
  never replaced with zero. The concise footer note distinguishes GPU board
  energy from total system electricity.
- Currency: USD renders as `$1.29` / `$0.13/kWh` with two decimals; other
  currencies render as `CODE 1.29` with two decimals. Energy remains two
  decimals `kWh` above 1000 Wh and one decimal `Wh` below.
- Detailed `E` retains instantaneous, driver-averaged, rolling average, session
  average, observed peak, P95, enforced/power limit, active/inactive energy,
  measured/estimated breakdown, graphs/kJ, J/graph, dual g/J and g/kWh
  efficiency, daily projection, rate/cost and the differing-average warning.
  Compact mode does not show these detailed-only fields.

### 11.2 MicroPool compact Network panel

Normal compact `N` is a balanced two-column panel with three rows per column:

```text
── Node ────────────────────────  ── Network ───────────────────
  Status        Synchronized       Difficulty      8
  Height        16330435           Network rate    17.067 g/s
  RPC latency   1.8 ms             Time to find    18.8 s
```

- `Node`: `Status`, synchronized `Height` (same height color rule as §6.3), and
  `RPC latency`. Missing/disconnected telemetry shows `N/A` in muted overlay.
  `Work` warnings for stale status/template or withheld tip remain an extra
  yellow row; genuine node errors remain red.
- `Network`: `Difficulty`, `Network rate`, `Time to find`. Available difficulty
  and network rate are teal; estimated time to find is blue; unavailable or
  invalid values are muted overlay `N/A`.
- Status colors: synchronized green; degraded/reconnecting/synchronizing or
  unsynchronized yellow; offline/disconnected, unavailable/error/fault, or
  reliably substantially-behind synchronization red. This is display-only and
  does not alter daemon synchronization or authority logic.
- RPC latency display thresholds (presentation only): healthy `<= 5 ms`
  (green), elevated `> 5 ms` and `< 50 ms` (yellow), severe `>= 50 ms` (red).
  The documented constants are `kRpcLatencyElevatedNs = 5,000,000` and
  `kRpcLatencySevereNs = 50,000,000`.
- Detailed `N` keeps diagnostics: source/template freshness/tip authority,
  optional target height when it differs, nettype, reconnect/timeout/error and
  reorg/tip counters, top block/template and reorg counters, reconciliation and
  eligibility diagnostics and rewards/effort methodology. The compact Height
  row is owned by Node; detailed Node shows an additional `Target height` only
  when it differs, avoiding a duplicate healthy height metric.

### 11.3 Whole-panel review rules

- Compact panels use two balanced columns where width permits and stack cleanly
  below the shared threshold (80 columns for Energy/Network two-column views).
- No metric is duplicated within a panel; warnings, staleness, Guardian
  conditions and failures remain visible and are never hidden for symmetry.
- Developer-facing detail (solver rates/graphs, started/completed graph counters,
  job-switch trim/search/recovery timings, raw template/reorg/error counters and
  detailed electrical breakdowns) lives in detailed mode; operator-facing
  summaries, shares/blocks, persistence health, help, startup, event lines and
  shutdown presentation remain concise and aligned to the shared 13-column label
  grid.
- Existing navigation keys, preferences, JSON schema/content, ANSI/ASCII
  fallbacks and integrated/standalone shutdown help are unchanged.

## 12. TST-UI-001R2 interaction consistency

R2 closes the interaction differences found in the R0/R1 review without changing
the Mocha visual language or product-specific panels.

### 12.1 H/Overview uses the periodic dashboard

- `H` in both products is the same overview renderer used by periodic summaries
  and shutdown output. It is no longer a separate developer performance view.
- TST Swap Miner removed the standalone `performance_panel`; `render_panel('H')`
  converts the existing Observatory envelope/worker JSON to a snapshot and calls
  the shared `render_dashboard` function. Interactive `H` in the supervised
  parent console uses the same renderer through the JSON overload of
  `Display::dashboard(...)`; non-supervised sessions reuse the latest snapshot.
- Compact `H` keeps the shared R1 dashboard geometry: `Session` / `Performance`
  and `Shares` / `Connection` columns on wide terminals, stacked cleanly when
  narrow.
- Detailed `H` adds diagnostic-only sections below the overview:
  `Throughput diagnostics` (`Solver rate`, `Solver graphs`, `Window`, `Started`,
  `Completed`) and `Job diagnostics` (`Stale done`, `Discarded`, `Job switches`,
  `Trim time`, `Search time`, `Recovery`), plus per-device `Utilization` when
  telemetry provides it. Compact mode omits all of these developer fields.
- MicroPool already shared `home_block` between `H` and periodic summaries; R2
  locks that equality with byte-for-byte tests in compact and detailed modes at
  80, 100 and 120 columns.

### 12.2 Shared shortcut names and feedback

Both products use the same operator-facing names and confirmation text:

| Key | Shared name | Feedback |
|---|---|---|
| `H` | `Overview` | Dashboard block (no standalone panel title) |
| `A` | `Accepted shares` | `Accepted shares On` / `Accepted shares Off` |
| `J` | `New jobs` | `New jobs On` / `New jobs Off` |
| `V` | `Verbosity` | `Verbosity quiet` / `Verbosity normal` / `Verbosity verbose` |
| `C` | `Display` | `Display compact` / `Display detailed` |

- Help panels use these labels and state values (`Overview`, `Accepted shares`,
  `New jobs`, `Verbosity`, `Display`) consistently; product-specific panels and
  session controls stay unchanged.
- TST Swap Miner single-session and Constellation interactive paths both handle
  `C` and `V` with the same lowercase confirmation text and persist the
  resulting preferences; Constellation previously handled only `A` and `J`.
- MicroPool `A`/`J` confirmations now match the shared wording
  (`Accepted shares`, `New jobs`), while its existing `C`/`V` wording and
  preference persistence are unchanged.
- Compact/detailed mode continues to control density across dashboards, panels
  and applicable event lines; no safety warning, Guardian state, stale condition
  or failure message is hidden by compact mode.

## 13. TST-UI-001R3 audit remediation (clarifications only)

R3 resolves the findings of the independent TST-UI-001-AUDIT-001 review
([`receipts/tst-ui-001-audit-001`](receipts/tst-ui-001-audit-001/README.md)). It
adds no feature and changes no panel; each item restates an existing rule that
the R0–R2 implementation did not meet.

- **Energy units (§5).** Every `Energy` value, aggregate or per-device, is
  `joules / 3600` in `Wh`. Per-device rows sum to the aggregate whenever every
  device is covered; a partial aggregate keeps the `partial (N/M GPUs)` suffix.
- **Aggregate temperatures (§6.4).** The multi-GPU aggregate `Core` range uses the
  Guardian core limit exactly like the per-device rows (worst device decides the
  color); without an applicable limit it stays neutral text.
- **Exit state (§3).** An exit reason is red when it names a failure: `fail`,
  `error`, `fault`, `exhaust`, `abort`, `corrupt`, `denied`, `crash`, `lost`,
  `reconnect` or `timeout`. Configured run limits (`duration_limit`,
  `graph_limit`, `submission_limit`) and operator interrupts stay neutral.
- **Unavailable values (§4).** When a telemetry JSON payload carries no uptime
  the overview shows `N/A`; when it carries no rolling rate `Current rate` is
  `N/A` — the session average is never shown as the current rate. The overview
  panel context carries the configured pool endpoint and worker.
- **Counters (§5).** MicroPool share counters (`Accepted`, `Rejected`, `Stale`,
  `Duplicate`, `Mismatched`, `Predecessor`) and block counters are grouped with
  commas from 10,000 upward in the Overview, Shares and Blocks panels and event
  lines; heights, difficulty and ports stay exact digits. JSON is unchanged.
- **RPC latency (§11.2).** Exactly 5 ms is healthy (green); only `> 5 ms` is
  elevated.
- **Build contract.** Every executable that compiles `console_panels.cpp` also
  compiles `pool_display.cpp` (the shared overview renderer).
