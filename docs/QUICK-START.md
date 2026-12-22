<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Quick start

From an extracted package to mining Swap (XWP). You need your pool's address and the login it expects: a worker name for your own [MicroPool](MICROPOOL.md#connect-the-miner),
or a public wallet address if another pool asks for one. See [Installation](INSTALLATION.md) if you have not extracted the package yet.

> **Running your own pool?** TST Swap MicroPool needs your own synchronized Swap node first. See [Set up your Swap node](https://github.com/TheSummerTriangle/tst-swap-micropool/blob/main/docs/NODE-SETUP.md), then [Connect the miner](MICROPOOL.md#connect-the-miner).

## 1. Run setup

Open a terminal in the extracted folder.

**Linux**

```sh
./tst-swap-miner --setup
```

**Windows (PowerShell)**

```powershell
.\tst-swap-miner.exe --setup
```

Setup has two screens. Move with `Tab` and the arrow keys, select with `Enter`, cancel with `Esc`.

**Screen 1: connect to your pool.** Enter the pool address (`host:port`) and the login your pool asks for. For your own MicroPool the login is only a worker name such as `rig1`,
because the pool pays to the address in its own configuration. Use a public wallet address only if the pool asks for one.

**Screen 2: ready to save.** A short summary shows your detected GPU and whether [thermal protection](THERMAL-PROTECTION.md) is on.

| Choice | What happens |
|---|---|
| **Save and start mining** | Saves your profile and starts mining in this terminal. There is no second confirmation. |
| **Save and exit** | Saves the profile and stops. This is the default if no supported GPU is found. |
| **Customize settings** | Optional extras: backup pool, memory layout, thermal protection, local dashboard, statistics and console style. |
| **Back** | Returns to screen 1. |

Mining never starts unless you choose **Save and start mining**.

On Windows, the setup wizard and MicroPool mining have been played through natively on the reference RTX 3080. That was a playtest, not a full qualification.

## 2. Mine

The miner prints a startup checklist (profile, engine, GPU, driver, protection, pool), then live results in the same terminal.
It is an ordinary foreground program. Stop it with `Q` or `Ctrl+C`.

| Key | Shows |
|---|---|
| `H` | Graph rate and performance |
| `G` | GPU details, temperatures, power |
| `E` | Energy and efficiency |
| `S` | Shares |
| `N` | Pool connection |
| `P` / `R` | Pause / resume. Resume never overrides a safety pause. |
| `?` | All keys |
| `Q` | Stop |

More in the [console guide](CONSOLE.md).

## 3. Next time

Start your saved profile directly, or run `--setup` again to change it.

**Linux**

```sh
./tst-swap-miner --run --config ~/.config/tst-swap-miner/config.json --profile default
```

**Windows (PowerShell)**

```powershell
.\tst-swap-miner.exe --run --config "$env:APPDATA\tst-swap-miner\config.json" --profile default
```

## Start without the wizard

If you prefer not to use setup, give the miner your pool details directly:

**Linux**

```sh
./tst-swap-miner --run --pool HOST:PORT --login LOGIN --pass x
```

**Windows (PowerShell)**

```powershell
.\tst-swap-miner.exe --run --pool HOST:PORT --login LOGIN --pass x
```

Replace `HOST:PORT` with your pool address and `LOGIN` with the login it expects (a worker name such as `rig1` for your own MicroPool, or a public wallet address if the pool asks for one). Mining runs until you stop it.
`./tst-swap-miner --help` lists every option, and [Configuration](CONFIGURATION.md) explains profiles and settings files.

## If something goes wrong

Run `./tst-swap-miner --diagnostics` and see [Troubleshooting](TROUBLESHOOTING.md).
