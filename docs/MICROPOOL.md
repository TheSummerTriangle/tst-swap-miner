<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# MicroPool

A **MicroPool** is a small pool for one operator. Your miners connect to it, and it takes its work from your own Swap node, so you mine solo
without a public pool. You give the miner its address and a login.

MicroPool is the supported way to mine with TST Swap Miner.

## Two projects share the name

| | What it is | Status |
|---|---|---|
| **MicroPool** (`swap-dev/micropool-gui`) | The original desktop application for a personal Swap pool. | The pool the miner's qualification sessions ran against. |
| **[TST Swap MicroPool](https://github.com/TheSummerTriangle/tst-swap-micropool)** | A native, lightweight rewrite that keeps the original's wire protocol. | **In development.** Not yet a production pool, and it cannot yet submit blocks to a live Swap node. |

## Connect the miner

Point the miner at the pool's address and use a login the pool accepts. In setup, enter them on screen 1. From the command line:

```sh
./tst-swap-miner --run --pool POOL_HOST:14650 --login WALLET --pass x
```

- `14650` is a typical MicroPool mining port, and yours may differ. Use the address your MicroPool shows.
- A MicroPool login can carry a fixed share difficulty after a dot (`rig1.100`). Without one, the difficulty is 1.
- To keep working if a pool is down, add a backup pool under **Customize settings** in setup, or see [Configuration](CONFIGURATION.md).

## Keep it on a network you trust

MicroPool speaks plain TCP with no encryption. Run it on a machine and a network you control, and do not expose its mining port to the internet.
TST Swap Miner's own local services listen on `127.0.0.1` unless you choose otherwise.

## See your node in the miner (optional)

If you run a Swap node, the miner can show its sync state and height in the network panel (`N`). This is read-only, off by default,
and works with any node on your own machine, with or without a MicroPool. Details: [MicroPool and node integration](MICROPOOL-NODE.md).

## What has been tested

- The miner's ten-minute qualification sessions on the RTX 3080 ran against a LAN MicroPool. See [Performance](../README.md#performance).
- The miner's protocol handling is tested against a recorded MicroPool exchange. See [Stratum](STRATUM.md).
- TST Swap MicroPool has been tested against recorded fixtures and simulated nodes only. It has not mined a live block, so use the original MicroPool for real mining until it does.

Pool protocol details for developers: [Stratum](STRATUM.md).
