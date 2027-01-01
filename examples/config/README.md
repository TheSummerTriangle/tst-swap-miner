<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Example configuration profiles

These are non-secret, synthetic examples for the configuration schema described
in [docs/CONFIGURATION.md](../../docs/CONFIGURATION.md). Replace placeholders
such as `YOUR_WORKER_ADDRESS` and `0000:01:00.0` locally; never commit real pool
credentials or private host details.

Validate without starting mining (release package; source developers may use the
`tst-session` target for the same commands):

```sh
./tst-swap-miner --validate-config examples/config/mocha.json
./tst-swap-miner --validate-config examples/config/mocha.json --profile lan-guardian
./tst-swap-miner --validate-config examples/config/minimal-mainnet.json
```

Generate a fresh template:

```sh
./tst-swap-miner --generate-config ~/.config/tst-swap-miner/config.json
```

- `mocha.json`: shared defaults plus `default`, `detailed`, `quiet`, `mainnet`,
  `lan-guardian` and `persistent` profiles. The default profile is `default`
  and has no pool credentials.
- `minimal-mainnet.json`: one explicit live-pool configuration with a public
  placeholder login, human console, watchdog and Observatory monitor port.
- `observatory-2.json`: Observatory 2.0 dashboard/history/electricity example.
  `node.enabled` is false by default; the `observatory-node-loopback` profile
  shows an explicit read-only loopback node RPC opt-in (no discovery).
  Validate with `--profile observatory-node-loopback`; it does not start
  mining or connect to a node.
