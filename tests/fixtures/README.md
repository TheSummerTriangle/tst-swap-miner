<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Swap Cuckaroo29s fixtures

## Mainnet blocks

On 2026-12-12 UTC, the synced Swap v3.4.1 node on the reference host returned these
non-orphan mainnet blocks through `get_block` with `fill_pow_hash: true`.
The operator's local receipts are saved as `.local/swapd-block-<height>.json`.
Each block contains only its miner transaction, so the node-reported miner
transaction hash is the transaction tree root and the transaction count is 1.

| Height | Mainnet block hash | SHA-256 of exact RPC response |
| --- | --- | --- |
| 16276122 | `20e4418abdcfe8fbd23f161fda472625ad9e060b5a51cdf7885480e1a59ddd0e` | `7bfce704ea19a867807a68af215778cd6508f797623643ce22597ece2bc9c19e` |
| 16276123 | `a44b70e207837a733f6519804460736c73d951066972dbe6ce66b7cd1c4808ba` | `405591782eae676944d5d504f07967d43a6fc6e61fe5382fa39733e6a84578eb` |
| 16276124 | `3fd0d1c3a9ba1500667faea25a6f1a23bb456df6a4c1c52f699737179b4ea3cb` | `0b88f10d4f1105e21394fce87cda72e86171c0c495c02d4355265a542feddf4c` |

The seven lines in each `swap-mainnet-<height>.txt` are:

1. Hex hashing blob (including the eight-byte header nonce, excluding the search nonce).
2. Unsigned decimal 32-bit search nonce.
3. Comma-separated decimal edges decoded from the 128-byte little-endian cycle.
4. Decimal block difficulty from `wide_difficulty`.
5. Node-reported PoW hash in node byte order.
6. Exact serialized header through the end of its cycle from the RPC block blob.
7. Node-reported miner transaction hash.

See the [pinned v3.4.1 hashing blob implementation](https://github.com/swap-dev/swap/blob/32dd8f1755cb4a602909f4979ebd5a5caf637855/src/cryptonote_basic/cryptonote_format_utils.cpp)
and [Cuckaroo29s reference verifier](https://github.com/swap-dev/swap/blob/32dd8f1755cb4a602909f4979ebd5a5caf637855/src/crypto/cuckaroo/cuckaroo29s.cpp).
The tests compare the header encoding, SipHash keys, graph edges and cycle hash
against the pinned implementation and the PoW hash against the running node.
They check that the verifier and CLI reject mutations and the verifier rejects
an insufficient target. The graph check enumerates the recorded proof edges
using the solver's 64-edge generation primitive.

## Reduced fixture

`reduced-10-v1.txt` is a synthetic 10-bit, 32-edge cycle.
[Its provenance](reduced-10-v1.md) records the deterministic job and reduced-only
oracle checks. The 29-bit verifier rejects this fixture.

## Micropool TCP exchange

`micropool-reject.jsonl` records alternating requests and replies from the
the reference host micropool (commit `3988c3ed5fed52f3b07dbd3b5bdfc7f774bb5500`) on
2026-12-12 UTC. SHA-256 is
`846969e94d551e1e13a2524e06a79521c4b7886a2393e1903de44a75cf57133e`.
The login uses a disposable worker label. The real job at height 16276148
was followed by a deliberate invalid test submission, and micropool returned
`-32502 wrong hash`. The test replays that exchange, then substitutes a
historical block's verified work to check the live submit encoder and target.
