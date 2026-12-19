<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Showcase assets

Original artwork for the README and repository presentation, drawn from code by [`make_assets.py`](../../showcase-001/make_assets.py).

| File | Use |
|---|---|
| `banner.svg` | README banner: TST mark and product name. Text converted to outlines, so it needs no fonts. |
| `mark.svg` | Square mark: the TST lettering on a Blue tile. Reads at 16 px. |
| `wordmark-miner.svg` | TST Swap Miner lockup. |
| `wordmark-micropool.svg` | TST Swap MicroPool lockup, same grid and proportions. |
| `social-preview.png` | 1280 × 640 repository social preview, for upload under Settings → General. |
| `console.png` | The Mocha console from the miner's own renderer, driven with fixture telemetry. Not a measurement. |

Palette: [Catppuccin Mocha](https://github.com/catppuccin/catppuccin) (MIT), with Blue `#89b4fa` as the accent.
Typefaces: Inter and Inter Display (SIL Open Font License 1.1) for the wordmark outlines; JetBrains Mono (SIL Open Font License 1.1) for the console image.
The TST lettering is drawn on a 5 × 5 grid with one-cell strokes, flat, with no imagery. The terminal startup logo in `src/cli/pool_display.cpp` uses the same grid, so GitHub and the console show the same mark.
The artwork is original and copies no other project's branding.
