<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Troubleshooting

Start with `./tst-swap-miner --diagnostics` (`.\tst-swap-miner.exe --diagnostics` on Windows). It prints a local report, redacts credentials, needs no driver and never starts mining.
Add `--diagnostics-export PATH` to save it as a JSON file you can share.

**On this page:** [Starting](#starting) · [Mining](#mining) · [Guardian or temperatures](#guardian-or-temperatures) ·
[The console](#the-console) · [Windows](#windows) · [Getting help](#getting-help)

## Starting

| Symptom | What to try |
|---|---|
| **Save and start mining** is unavailable in setup | No supported GPU or driver was found. Run `--diagnostics`, and check that you have an NVIDIA driver from the R580 series or newer. |
| The driver is reported as unsupported or too old | Install the current official NVIDIA driver. You do not need the CUDA toolkit. |
| Not enough GPU memory | Close programs that use the GPU, then run `--list-devices` to see free memory and which layout fits. See [Hardware](HARDWARE.md#memory). |
| The miner refuses to start after you saved | Keep `tst-swap-miner` and the other program files in one folder and run it from there. Setup starts the solver from that folder. |
| A yellow `Physical: not established` line in the startup checklist | Your exact GPU and driver pairing has not been tested. It is a notice, not an error, and mining continues. |

## Mining

| Symptom | What to try |
|---|---|
| The pool connects but you see no shares | Check the pool address, and that your wallet or login is in the format your pool expects. Shares are found at random, so give it a few minutes. |
| The miner connects to your own MicroPool but gets no work | The pool's Swap node is probably still synchronizing or not running. Check the node panel (`N`) in the pool's console. See [Set up your Swap node](https://github.com/TheSummerTriangle/tst-swap-micropool/blob/main/docs/NODE-SETUP.md#common-mistakes). |
| The miner cannot reach your own MicroPool | A pool listens on `127.0.0.1` by default. For a miner on another computer, the pool must be set to listen on your private network address, and a firewall must allow the port from your own network. See [Connect TST Swap Miner](https://github.com/TheSummerTriangle/tst-swap-micropool/blob/main/docs/NODE-SETUP.md#5-connect-tst-swap-miner). |
| Shares are rejected | Read the reason on the console's `REJECT` line. If every share is rejected, check your pool address and login. |
| Mining stops and restarts | The miner attempts bounded solver reinitialization after a crash or sustained degradation (including persistent retries), then stops safely and says why (`solver_recovery_failed` if recovery is exhausted). The reason is in the console and, with Guardian on, in its diagnostics journal. |
| The rate is lower than you expected | The qualified RTX 3080 12 GB reaches about 15.4 to 15.6 g/s. Other cards have no measured figure. Heat, a power limit or a busy GPU lower it, and the GPU panel (`G`) shows throttling. |

## Guardian or temperatures

| Symptom | What to try |
|---|---|
| Setup does not offer Guardian | Your GPU exposes no readable temperature sensors to the miner. Mining works without it. |
| Mining paused and says `Guardian cooling` | A sensor reached its limit. Mining resumes by itself when the GPU has cooled. Check airflow, fans and dust. Pressing `R` cannot override this. |
| A temperature shows `N/A` | Your GPU or driver does not report that sensor. The miner shows it as unavailable and never as zero. [Optional Aurel](THERMAL-PROTECTION.md#extra-temperature-readings-optional) can add hotspot and memory-junction readings on some cards. |

More: [Thermal protection](THERMAL-PROTECTION.md).

## The console

| Symptom | What to try |
|---|---|
| Garbled characters or boxes | Use a terminal that supports UTF-8. The console falls back to plain ASCII when it detects one that does not. |
| No color, or colors you do not want | Set `NO_COLOR=1` for plain output. |
| Keys such as `H` and `G` do nothing | Keyboard controls work only in an interactive terminal. They are off when output is redirected, piped or set to `--output json`. |
| Text wraps badly | Widen the terminal. The console adapts to narrow, standard and wide windows. |

## Windows

| Symptom | What to try |
|---|---|
| Windows warns about an unknown publisher | The packages are not code-signed yet ([release signing](RELEASE-SIGNING.md)). Verify the [checksum](INSTALLATION.md#verify-the-download) before you run the program. |
| The setup wizard misbehaves | [Start without the wizard](QUICK-START.md#start-without-the-wizard), and include your `--diagnostics` output when you report it. |

## Getting help

Open an [issue](https://github.com/TheSummerTriangle/tst-swap-miner/issues) and include your `--diagnostics` output. It redacts credentials.
Never post your wallet's private key, view key, seed or password, and the miner never needs them.
