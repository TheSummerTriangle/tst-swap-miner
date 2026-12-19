<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Mocha 2.2 and 2.3 console previews

These previews are generated from the CPU-only console test binary with
synthetic telemetry. They contain the exact ANSI colour spans the console emits,
not hand-written colour examples.

- [Rendered HTML preview](previews/mocha-2.2.html) - open in a browser.
- `previews/banner-80.ansi` / `banner-80.txt`
- `previews/routine-80.ansi`
- `previews/summary-80.ansi` / `summary-80.txt`
- `previews/multi-routine-100.ansi`
- `previews/multi-summary-100.ansi`
- `previews/events-60.ansi` - accepted/rejected/job/network/Guardian/watchdog,
  warnings/errors and toggle confirmations.
- `previews/panel-{performance,gpu,energy,shares,network,engine,help}-{40,60,80}.ansi`
- `previews/panel-gpu-80-multi.ansi`
- `previews/panel-*-60.txt` - ASCII/colorless fallbacks.

View a raw ANSI preview in a colour-capable terminal:

```sh
cat docs/previews/panel-gpu-60.ansi
```

Regenerate after console changes:

```sh
cmake --build build --target tst-console-display-tests
python3 tests/collect_console_previews.py build/tst-console-display-tests docs/previews
```

The fixtures use a single RTX 3080-class device (and two devices for multi-GPU
layouts) with plausible rates, power, temperature, VRAM, energy and node state.
They do not claim a benchmark result; no GPU, pool, node or coordinator was
contacted.

## Colour map

| Role | Catppuccin Mocha | Example |
| --- | --- | --- |
| Product identity | Blue `#89B4FA` | The TST mark and `TST Swap Miner` in the startup block |
| Headings | Mauve `#CBA6F7` | `GPU 0`, panel headers, keys |
| Accepted / healthy | Green `#A6E3A1` | accepted count, `Armed`, `Running`, `On` |
| Graph rate | Blue `#89B4FA` | `15.68 g/s`, averages |
| Power | Peach `#FAB387` | `342 W`, board energy |
| Efficiency | Teal `#94E2D5` | `0.046 g/J`, verified proofs, confirmations |
| Jobs / network | Sapphire `#74C7EC` | `JOB`, difficulty |
| Warnings | Yellow `#F9E2AF` | pause, reconnect, hotspot, partial coverage |
| Faults / rejects | Red `#F38BA8` | rejected/lost, faults, exit reason |
| Primary text | Text `#CDD6F4` | device names and values |
| Secondary | Overlay `#7F849C` | labels, units, unavailable states |
| Separators | Surface `#585B70` | rules, interpuncts |

ASCII/colorless fallbacks use `|`, `-`, `C` and contain no bytes at or above 128.


## Mocha 2.3 setup and diagnostics previews

The 2.3 campaign adds rendered wizard and diagnostics states, including
validation errors, cancellation, successful completion, review screens and the
diagnostic report at 40/60/80 columns with ASCII/colorless fallbacks:

- [docs/previews/mocha-2.3.html](previews/mocha-2.3.html)
- `docs/previews/mocha23-setup-*.ansi` / `.txt`
- `docs/previews/mocha23-diagnostics-*.ansi` / `.txt`


## MOCHA-003 STARLIGHT previews

Before/after ANSI, ASCII/colorless, setup, diagnostics and compatibility state
previews for the presentation polish pass:

- [HTML before/after preview](previews/mocha-003.html)
- `previews/mocha-003/before/` — frozen RC-001 representative frames
- `previews/mocha-003/after/` — 32/40/60/80/120-column sweep, 1/2/4/8-device
  layouts, compact/detailed modes, startup/shutdown, events, all panels,
  missing sensors, partial energy, thermal pause, recovery, fan fields and
  compatible/unqualified/unsupported wizard and diagnostics states.

See [MOCHA-003-STARLIGHT.md](MOCHA-003-STARLIGHT.md).

## MOCHA-008-R1 routine rendering polish previews

Before/after readable previews for stable routine layouts, compact mode field
selection, explicit unavailable values and multi-GPU compact aggregates:

- [docs/MOCHA-008-R1-PREVIEWS.md](MOCHA-008-R1-PREVIEWS.md)
- Regenerate the after column with
  `python3 tests/collect_mocha008_r1_previews.py build/tst-console-display-tests docs/MOCHA-008-R1-PREVIEWS.md`
  or pass a baseline binary compiled with the pre-R1 `pool_display.cpp` as the
  third argument for the before column.

## MOCHA-009 panel and whole-console refinement previews

Before/after synthetic captures for the adaptive H/E/S/N/T/? panels and
whole-console startup/event/summary output:

- [docs/MOCHA-009-PREVIEWS.md](MOCHA-009-PREVIEWS.md)
- Regenerate the after column with
  `python3 tests/collect_mocha009_previews.py build/tst-console-display-tests docs/MOCHA-009-PREVIEWS.md`
  or pass the R2 baseline test binary as the third argument for the before
  column.
