<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# MicroPool

A **MicroPool** is a small pool for one operator. Your miners connect to it, and it takes its work from your own Swap node, so you mine solo
without a public pool. You give the miner its address and a login.

MicroPool is the supported way to mine with TST Swap Miner.

## Two MicroPools

| | What it is | Status |
|---|---|---|
| **[TST Swap MicroPool](https://github.com/TheSummerTriangle/tst-swap-micropool)** | The companion pool from the same project: native C++, Linux and Windows, zero developer fee, a durable SQLite block ledger and a read-only Mocha console. It keeps the original's wire protocol, so this miner connects to it unchanged. | **0.1.0 Early Access.** It can mine mainnet and submit the blocks you find to your own node, both as explicit opt-ins. It is an unsigned preview and not yet production-ready. |
| **MicroPool** (`swap-dev/micropool-gui`) | The original desktop application for a personal Swap pool. | The pool this miner's ten-minute qualification sessions ran against. |

Which to choose? TST Swap MicroPool is built for this miner and is the one to try first if you want a lightweight, self-hosted stack
with one look and feel. The original is the pool behind this miner's longer qualification sessions.
Do not point both at the same node at the same time. If you run them side by side, give each its own port.

## Set up TST Swap MicroPool

1. **Run a Swap node and let it synchronize.** This is the step people miss. MicroPool takes its work from your own Swap node and sends the blocks you find back to it,
   so mainnet mining needs the official node **running, fully synchronized and on the same computer as the pool**. Its blockchain takes about **49 GB** of SSD space today and grows,
   so keep 100 GB or more free. Download, storage, synchronization and node settings are in **[Set up your Swap node](https://github.com/TheSummerTriangle/tst-swap-micropool/blob/main/docs/NODE-SETUP.md)**.
2. **Get the pool package** from its [README](https://github.com/TheSummerTriangle/tst-swap-micropool#download) and verify the checksum.
3. **Run `setup`.** Choose **Mock** to look around with packaged sample data, with no node or miner needed. For real mining choose **Mainnet**: a deliberate opt-in that needs your
   synchronized node, your public receiving address (never a private key or seed), durable storage and a fixed listening port.
   Read the [mainnet deployment guide](https://github.com/TheSummerTriangle/tst-swap-micropool/blob/main/docs/MAINNET-DEPLOYMENT.md) first.
   Setup asks "Enable mainnet block submission? [Y/n]" and the default is **yes**, so pressing Enter turns submission on. Answer `n` to keep
   the pool read-only: it then never sends a block to your node. (On the server it is the separate `--live-submit-blocks` flag, off by default.)
4. **Start the pool**, then connect the miner as below. The pool's own [documentation](https://github.com/TheSummerTriangle/tst-swap-micropool/blob/main/docs/README.md)
   covers configuration, the console and updates.

## Connect the miner

Point the miner at the pool's address and use a login the pool accepts. In setup, enter them on screen 1. From the command line:

```sh
./tst-swap-miner --run --pool POOL_HOST:14650 --login rig1 --pass x
```

- `14650` is the usual MicroPool mining port, and yours may differ. Use the address and port your pool shows.
- The login is a label for this rig. TST Swap MicroPool takes the address that receives rewards from its own configuration, not from the miner.
- A login can carry a fixed share difficulty after a dot (`rig1.100`). Without one, the difficulty is 1. TST Swap MicroPool rejects a malformed
  suffix instead of quietly falling back to 1.
- To keep working if a pool is down, add a backup pool under **Customize settings** in setup, or see [Configuration](CONFIGURATION.md).
- **Connected but no work, or no shares?** Check the pool's node panel: the pool gives out no work until its Swap node is synchronized. See the pool's [troubleshooting guide](https://github.com/TheSummerTriangle/tst-swap-micropool/blob/main/docs/TROUBLESHOOTING.md).

## Keep it on a network you trust

Both MicroPools speak plain TCP with no encryption or authentication. Run the pool on a machine and a network you control, and do not expose its
mining port to the internet. TST Swap MicroPool listens on loopback by default and needs an explicit opt-in to listen on a private LAN address.
TST Swap Miner's own local services listen on `127.0.0.1` unless you choose otherwise.

## See your node in the miner (optional)

If you run a Swap node, the miner can show its sync state and height in the network panel (`N`). This is read-only, off by default,
and works with any node on your own machine, with or without a MicroPool. Details: [MicroPool and node integration](MICROPOOL-NODE.md).

## What has been tested

- The miner's ten-minute qualification sessions on the RTX 3080 ran against a LAN original MicroPool. See [Performance](../README.md#performance).
- The miner's protocol handling is tested against a recorded MicroPool exchange. See [Stratum](STRATUM.md).
- With TST Swap MicroPool, one five-minute mainnet observation ran this miner on the Windows RTX 3080 12 GB, over a private LAN, against a pool
  on a local mainnet node. All 136 shares were accepted and none were rejected, the blocks found were confirmed, and the miner's graph rate was within 0.6% of the same
  window on the original pool. This is a short observation, not a qualification. Method and results are in the pool's
  [performance notes](https://github.com/TheSummerTriangle/tst-swap-micropool/blob/main/docs/PERFORMANCE.md).

## Early Access limits

TST Swap MicroPool 0.1.0 is an unsigned preview. A 24-hour live mainnet observation completed on 2026-12-22 with the deployed Early Access pool paired with a `MINER-REL-003` candidate miner; Windows qualification, seven-day endurance, restart and power-loss testing are still open,
and its [release gates](https://github.com/TheSummerTriangle/tst-swap-micropool/blob/main/docs/RELEASE-GATES.md) list what is and is not qualified.
Until those close, treat it as a preview you watch, not a service you leave unattended, and keep the original MicroPool available.

Pool protocol details for developers: [Stratum](STRATUM.md).
