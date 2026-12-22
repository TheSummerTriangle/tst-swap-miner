<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Thermal protection

**Guardian** is TST Swap Miner's optional thermal protection. It watches your GPU's temperature sensors while you mine and
pauses or stops mining when a limit you can see is reached. Setup offers it when your GPU's sensors are readable.

## What Guardian does

- Reads core, hotspot, memory and, when an authoritative qualified reading is detected, VRAM memory-junction temperatures.
- **Pauses mining at a limit.** Mining resumes on its own once every sensor has cooled below its limit by a margin (5 °C by default) for at least three seconds.
- **Refuses to mine blind.** If a sensor it relies on goes missing or stale, mining pauses, and the session ends if readings stay unavailable for five seconds.
- **Ends the session if the driver reports the GPU lost.** It does not try to recover hardware.
- **Recovers sustained solver degradation.** Persistent solver retries or a sustained abnormal graphrate trigger a bounded solver reinitialization with cooldowns while preserving statistics and diagnostics. If recovery fails, the session stops safely with a clear reason. Guardian thermal pauses and stops always take precedence.
- Restarts a failed solver a few times (five by default) with backoff, then stops and says why.

## What Guardian never does

Guardian only reads sensors. It never changes clocks, voltage, fan speeds or power limits, and it never turns off your GPU's own driver protections.
It protects a mining session. It is not a substitute for adequate cooling.

## Limits

When setup turns Guardian on for a new profile, it uses these limits, and only for the sensors your GPU exposes:

| Sensor | Default limit |
|---|---|
| GPU core | 80 °C |
| Hotspot | 95 °C |
| Memory | 95 °C |
| VRAM memory junction (auto) | 95 °C |

The VRAM memory-junction limit arms automatically only from authoritative telemetry on the exact qualified device/driver pairing; an explicit threshold can be configured with `guardian.memory_junction_c` or `--guardian-memory-junction-c`. Unqualified, display-only, unsupported or missing automatic telemetry is reported explicitly and never arms protection or blocks mining; stale telemetry after arming or with an explicit limit pauses and then stops safely. Status distinguishes armed, cooling, unsupported, unavailable, stale, fault and disabled conditions.

Screen 2 of setup shows the limits that will apply before you start. To change them, choose **Customize settings** in setup,
or see the [Guardian reference](GUARDIAN.md) for the command-line options.

## What you will see

Guardian reports in the startup checklist (`Guardian  Armed - core 80 C, hotspot 95 C, memory 95 C`) and in the GPU panel (`G`).
If it pauses mining, the console says so, for example:

```text
GUARD     pause · core_hot
WARNING   Guardian cooling; mining will resume automatically
```

## Pause and resume yourself

Press `P` to pause and `R` to resume. `R` never overrides a thermal, cooling or sensor protection: if Guardian has paused mining for safety, it stays paused until it is safe.

## Extra temperature readings (optional)

Some NVIDIA GPUs expose hotspot and memory-junction temperatures only through a separate NVIDIA library (NVAPI). TST Swap Miner can show them in the console
if you choose to install it. This is called **Aurel**. Display of optional readings is off unless you enable it, and installation always asks before downloading anything. Guardian can use authoritative qualified VRAM junction telemetry for automatic VRAM protection even without the optional display toggle; hotspot, display-only and unqualified-driver readings never become safety-authoritative. See [Aurel installer](AUREL-INSTALLER.md); `./tst-swap-miner --check-advanced-thermal` reports what is available without changing anything.

## What has been tested

Guardian is integrated and CPU-tested, and it has run on a physical RTX 3080. Which sensors exist depends on your GPU and driver, so protection coverage varies by card.
Missing sensors are reported as unavailable instead of being shown as zero.
Related: [Hardware](HARDWARE.md) · [Troubleshooting](TROUBLESHOOTING.md#guardian-or-temperatures).
