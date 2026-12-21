# MOCHA-006 setup wizard redesign

Stacked on MOCHA-006 FIRST LIGHT PR #68 (`5b4a087`). The revised normal path has two interactive screens, based on the owner's updated acceptance criteria.

## Normal setup

1. Enter the pool address and public wallet address or pool login. Enter validates each field and moves to the next control. Continue is focused after both fields are entered.
2. Review the short hardware and Guardian summary. **Save and start mining** is focused when the selected hardware and protection are supported. Enter validates and saves the profile, then hands over to the existing foreground miner process. **Save and exit** is focused when mining is unavailable. Save-only prints a completion message and returns immediately. A successful start prints the handoff message and launches immediately.

The focused action has a high-contrast background in the color terminal and a focus marker and brackets in ASCII fallback. Inputs have outlined boxes, a visible cursor and placeholders. Tab, Shift-Tab, Up and Down navigate. Escape offers cancellation. Optional pages scroll their form rows to keep the focused control visible on short terminals.

[Terminal previews from the production renderer](MOCHA-006-WIZARD-PREVIEWS.md) show the normal path at 80, 40 and 32 columns, the optional menu, and protection resolution.

## Customize settings

| Category | Settings |
|---|---|
| Pool and worker | Backup pool, masked worker credential, optional TCP reachability check |
| Hardware and Guardian | Automatic or supported explicit memory layout, Guardian, explicit resolution of unavailable existing protection |
| Additional monitoring | Optional Aurel temperature monitoring and consent-based installation, localhost Observatory dashboard and port |
| Display and statistics | Local statistics, history, electricity rate, console style, notifications |
| Profile and file | Profile name and configuration path |

The configuration schema is unchanged. Existing profiles retain their explicit layout, additional failover endpoints, console output and notification settings, statistics currency and history settings, Observatory port and compatible Guardian limits. Replacing an existing profile or unreadable configuration still requires an explicit save gate.

Guardian is recommended for a fresh profile when temperature sensors are readable, with the existing 80 C core and 95 C hotspot/memory defaults applied only to supported sensors. For existing incompatible protection, the wizard blocks starting and asks for explicit resolution. Users may retain their limits and save only, apply supported temperature limits while retaining readable existing limits, or explicitly disable Guardian. The runtime Guardian policy remains the authority at mining start. Aurel provides additional temperature monitoring; reliable VRAM junction telemetry can arm automatic Guardian VRAM protection while other advanced readings remain display-only. Existing Aurel settings are preserved even if the optional provider is unavailable. Unsupported choices are identified and skipped during navigation. Aurel metadata lookup, library installation and the larger fallback each require consent before network acquisition.

## Focused validation

Run only the CPU-only wizard targets and PTY tests from a clean checkout. The PTY harness uses temporary configuration directories, synthetic CUDA and NVML drivers, synthetic wallet/logins and a loopback TCP listener. The start action hands off to a CPU-only executable, which refuses mining before any pool connection. No physical GPU workload is used.

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DTST_ENABLE_CUDA=OFF
cmake --build build --target tst-cli tst-setup-tests
build/tst-setup-tests
python3 tests/check_setup_wizard.py build/tst-cli build/libtst-fake-nvml.so docs/MOCHA-006-WIZARD-PREVIEWS.md
```

Verified on Linux CPU-only Release: **5,527 model assertions and 264 PTY assertions passed**.

Coverage includes focus and validation, no-color/ASCII and narrow terminal fallback, optional settings and masked credentials, connection checks, profile preservation and collision cancellation, failed-save and Ctrl-C paths, unavailable layouts/Guardian/Aurel, existing multi-GPU protection coverage, explicit Guardian repair/disable/retain decisions, Aurel consent and support model, and single-action mining authorization. No shipping package build or live mining qualification is part of this change. Native Windows terminal rendering and foreground handoff remain untested in this Linux CPU-only environment.
