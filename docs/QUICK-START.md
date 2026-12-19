<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Quick start

From an extracted package to mining Swap (XWP). You need your MicroPool address and your public wallet address;
see [Installation](INSTALLATION.md) if you have not extracted the package yet.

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

**Screen 1: connect to your pool.** Enter the pool address (`host:port`) and your public wallet address or the login your pool asks for.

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
./tst-swap-miner --run --pool HOST:PORT --login WALLET --pass x
```

**Windows (PowerShell)**

```powershell
.\tst-swap-miner.exe --run --pool HOST:PORT --login WALLET --pass x
```

Replace `HOST:PORT` and `WALLET` with your pool address and public wallet address. Mining runs until you stop it.
`./tst-swap-miner --help` lists every option, and [Configuration](CONFIGURATION.md) explains profiles and settings files.

## If something goes wrong

Run `./tst-swap-miner --diagnostics` and see [Troubleshooting](TROUBLESHOOTING.md).
