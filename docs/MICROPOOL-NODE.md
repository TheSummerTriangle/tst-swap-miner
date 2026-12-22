<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Node status in the miner (optional, read-only)

This page describes the miner's optional, read-only **node status panel**, which can show a Swap node's sync state and height next to your mining.
It is separate from running your own pool. To set up the node that TST Swap MicroPool needs, see [Set up your Swap node](https://github.com/TheSummerTriangle/tst-swap-micropool/blob/main/docs/NODE-SETUP.md).

## Inspected interfaces

The pinned MicroPool GUI (`swap-dev/micropool-gui` at
`3988c3ed5fed52f3b07dbd3b5bdfc7f774bb5500`, as recorded in
[UPSTREAM.md](UPSTREAM.md)) was inspected directly:

- Mining TCP protocol: newline-delimited JSON-RPC methods `login`,
  `getjobtemplate`, `submit`. Responses are `ok`, `stale` or errors such as
  `-32501 low diff`, `-32502 wrong hash`, `-32503 duplicate`.
- Loopback control port (`ctrlport`, default 14651): accepts a TCP connection
  and calls `updateJob('ctrlport')`. It is a trigger, not a read-only status
  query, and is never contacted by TST Swap Miner.
- Worker/pool display state (`connectedMiners`, `shares`, `blocks`, worker
  difficulty, estimated graph rate) exists only inside the Electron renderer
  via IPC; there is no read-only HTTP/JSON status API.
- Block submission is performed by MicroPool via its configured daemon RPC
  (`submitblock`); the mining protocol does not report block candidate status
  to miners.

The pinned Swap daemon (`swap-dev/swap` at
`32dd8f1755cb4a602909f4979ebd5a5caf637855`, `core_rpc_server_commands_defs.h`
and `core_rpc_server.cpp`) exposes HTTP JSON-RPC `/json_rpc` read-only methods
used here:

- `get_info`: `height` (blockchain height = top height + 1), `target_height`,
  `difficulty`, `wide_difficulty`, `difficulty_top64`, `tx_count`,
  `tx_pool_size`, `alt_blocks_count`, `outgoing_connections_count`,
  `incoming_connections_count`, `mainnet`/`testnet`/`stagenet`, `nettype`,
  `top_block_hash`, `offline`, `version`, `status`.
- `get_last_block_header`: `block_header` with `height`, `hash`, `timestamp`,
  `difficulty`, `wide_difficulty`, `difficulty_top64`, `orphan_status`,
  `pow_hash`, etc. `depth = current_blockchain_height - height - 1`, so
  confirmations are `depth + 1 = info.height - block.height`.
- Other read-only methods exist (`get_block_header_by_height`,
  `get_block_headers_range`, `get_block`) but this implementation deliberately
  uses only `get_info` and `get_last_block_header` to keep polling bounded.
- Mutating methods (`submitblock`, `submit_block`, `generateblocks`,
  `pop_blocks`, bans, etc.) are never called. Wallet RPC is never used.

## Supported and unavailable data

| Information | Status | Source |
| --- | --- | --- |
| Pool connectivity, latency, reconnects/failovers | Supported | Existing miner pool connection telemetry |
| Pool identity | Unavailable | MicroPool has no read-only identity API; endpoint is not exposed |
| Connected worker statistics | Unavailable | Electron-local only; no read-only MicroPool API |
| Pool-wide performance | Unavailable | Not exposed by MicroPool or node RPC |
| Node network identity and version | Supported | `get_info` (`nettype`, `version`) |
| Node synchronization / offline state | Supported | Derived from `get_info` height, target_height, offline |
| Blockchain height and network difficulty | Supported | `get_info` exact wide difficulty string |
| Node peers | Supported | `get_info` incoming/outgoing counts |
| Observed non-orphan chain blocks | Supported | `get_last_block_header` while monitor runs |
| Subsequent confirmations | Supported | Recomputed each poll from current node height |
| Locally discovered proofs | Supported | `worker.shares.verified_solutions` |
| Pool-accepted shares | Supported | `worker.shares.accepted` |
| Block candidates | Unavailable | No read-only candidate signal; never inferred from accepted shares |
| Miner attribution of node blocks | Unavailable | Node RPC does not identify the finder |

## Configuration and scope

```json
{
  "node": {
    "enabled": false,
    "endpoint": null,
    "poll_interval_ms": 10000,
    "allow_lan": false,
    "confirmation_threshold": 6
  }
}
```

- Disabled by default; no discovery, port scanning or automatic connection.
- Endpoint must be `http://localhost:PORT`, `http://127.0.0.0/8:PORT`, or an
  RFC1918 IPv4 literal (`10/8`, `172.16/12`, `192.168/16`) only when
  `allow_lan: true`. HTTPS, credentials, query strings, fragments, DNS names
  and other paths are rejected.
- Poll interval is bounded to 1 s–5 min; confirmation threshold 1–100.
- Read-only requests use a 2.5 s deadline, bounded 1 KiB request and 64 KiB
  response, and run on a dedicated thread. Failure categories are sanitized
  (`connection_refused`, `connect_timeout`, `receive_timeout`, `http_status`,
  `invalid_json`, `rpc_error`, etc.); the endpoint is not included in
  telemetry or logs.
- Disconnection keeps last-known values but marks `available:false`,
  `fresh:false`, `stale:true`, increments `consecutive_failures` and records
  `last_error`. Recovery sets `available:true`, clears the error and increments
  `recoveries`.

## Block semantics

1. **Locally discovered proofs** — verified solutions reported by the worker
   (`worker.shares.verified_solutions`).
2. **Pool-accepted shares** — shares acknowledged by the pool
   (`worker.shares.accepted`). This is not block acceptance.
3. **Block candidates** — explicitly `unavailable`; neither MicroPool nor the
   read-only node interface provides a per-share candidate status. TST Swap Miner
   does not infer candidates from accepted shares.
4. **Node-observed chain blocks** — non-orphan headers read from the node while
   the monitor is running (`blocks.observed`, `accepted_by_node:true`,
   `source:"node_read_only"`, `attribution:"unavailable"`). These are not
   claimed to be mined by this miner.
5. **Confirmations** — `node height - block height` (Swap `depth + 1`), updated
   each successful poll; `confirmed` means confirmations >= configured
   threshold.

The mining protocol and MicroPool are not required for normal mining. Node
monitoring is an optional read-only addition.
