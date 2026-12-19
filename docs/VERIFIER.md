# Offline Cuckaroo29s verifier

The offline verifier checks Swap Cuckaroo29s cycles and exact share targets.
The test suite verifies three [historical Swap mainnet blocks](../tests/fixtures/README.md)
against the pinned Swap oracle and compares their proof hashes with the node.

## Build and CLI

Use CMake 3.20+ and a C++20 compiler. C99 compiles the admitted BLAKE2 reference.
Testing also requires Python 3, standard library only. All inputs are local;
configure, build, tests and the CLI make no network requests or downloads.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build --parallel 1
ctest --test-dir build --output-on-failure
./build/tst-verify --help
```

A library/CLI-only build can use `-DBUILD_TESTING=OFF` and does not
require Python or compile the test oracle.
On Windows, multi-configuration generators place executables under e.g.
`build/Debug/`; use `--config Debug` / `-C Debug` as applicable. Windows compilation
has not been validated; the implementation avoids POSIX, compiler-specific
wide integers, GPU runtimes and native-endian casts.

CLI syntax:

```text
tst-verify --pre-pow HEX --nonce DEC --proof E0,E1,...,E31 [--difficulty DEC]
```

`pre_pow` is the **exact supplied hashing blob**, excluding the search nonce and
including the allocated nonce8 for version 11. Hex has no `0x` prefix. Nonce and
edges are unsigned decimal uint32 values; difficulty is positive unsigned
128-bit decimal and defaults to 1. Whitespace, signs, overflow, unknown/duplicate
options and malformed encodings are rejected. CLI input is length bounded.
Exit 0 means the supplied cycle and target pass, exit 1 means proof/target
failure, and exit 2 means malformed CLI input. Output identifies the reason and,
for structurally valid proofs, the 32-byte cycle digest.

A deterministic negative example (expected exit **1**, not a valid fixture):

```sh
./build/tst-verify --pre-pow 0b0b --nonce 16909060 --proof 0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
```

This validates a supplied proof/job pair, not an entire block, blockchain, reward,
transaction tree or network-selected difficulty. A caller must establish those
separately. Do not treat accepting attacker-supplied difficulty 1 as validating a
mainnet block at its actual network difficulty.

## Shared C++ interface

Link `tst_consensus`; include [`tst/cuckaroo29s.hpp`](../include/tst/cuckaroo29s.hpp).
No GPU/vendor types cross the boundary. Jobs and proofs are borrowed through
`std::span<const ...>` and are not modified or retained. Functions use local
state and may be called concurrently on independent inputs.

```cpp
const auto result = tst::c29s::verify(pre_pow, nonce, edges, difficulty);
if (result) {
    // Proof and requested target pass; routing/submission belongs to the caller.
} else {
    // result.error identifies the failure. Never submit an invalid GPU proof.
}
```

- `derive_keys` hashes `pre_pow || nonce_be32` with BLAKE2b-256, then loads four
  little-endian 64-bit state words. It bounds raw pre_pow to 251 bytes because
  the official reference uses a 255-byte scratch buffer. This is an API safety
  bound, not an assertion that arbitrary longer byte strings are a consensus rule.
- `sipblock` implements the chained 64-index SipHash-2-4 transform, including the
  special last-output handling. `validate_cycle` requires exactly 32 strictly
  ascending, 29-bit indices and one complete cycle. Error categories distinguish
  size, range/order, endpoint mismatch, branch, dead end and short cycle.
- `pack_proof`/`unpack_proof` use 116 bytes with 29 least-significant-first bits
  per edge. `encode_proof`/`decode_proof` use **128 bytes** of little-endian uint32
  values for block-header serialization. These codecs check size/range, not
  cycle validity or order; `verify` is the proof acceptance interface.
- `cycle_hash` is BLAKE2b-256 of the 116-byte packed proof. `Hash` holds digest
  bytes in digest order; its difficulty integer is big-endian. `node_hash`
  reverses these bytes to match the official verifier's output buffer.
- `Difficulty.words` holds four little-endian uint32 limbs. `meets_difficulty`
  uses a portable 256-by-128-bit product and rejects overflow above bit 255.
  It reproduces the official 64-bit all-ones sentinel rejection. Zero difficulty
  is explicitly invalid at the API boundary; raw node arithmetic for invalid
  difficulty zero is not a supported comparison domain.
- `verify` checks input bounds and positive difficulty, cycle validity, proof
  hashing and requested difficulty, in that order. The digest is populated only
  after cycle validation; failure buffers are not a hash sentinel to submit.
- Text parsers and explicit byte encoders throw `std::invalid_argument` on bad
  input; allocation/hash infrastructure failures may throw standard exceptions.
  The CLI converts exceptions to input-error exit status. Verification of
  malformed proof spans returns `Error` rather than indexing out of bounds.

Future CUDA/OpenCL workers should produce an original job identity, uint32 nonce
and 32 edge indices. Preserve the exact job pre_pow/nonce8 and difficulty; sort
edges before submission, then call this CPU API independently of device code.
Do not make the verifier permissive to accommodate a mismatching GPU algorithm.
Before relying on this harness for GPU correctness, resolve the positive gate.

## Header serialization contract

`Header` contains major/minor version, timestamp, previous block hash and nonce8.
`hashing_blob(header, root, count)` accepts a **precomputed** transaction Merkle
root and total transaction count including coinbase. It implements the official
Cuckaroo hashing construction for versions 10 and 11:

```text
major_u8 | minor_u8 | timestamp_le64 | previous_32 | tree_root_32 |
transaction_count_unsigned_varint | [nonce8_le64 for v11]
```

The search nonce is appended big-endian only for graph-key derivation.
By contrast, `serialize_block_header(header, nonce, proof)` uses the actual block
header encoding:

```text
major_varint | minor_varint | timestamp_varint | previous_32 |
[nonce8_le64 for v11] | search_nonce_le32 | proof_32xuint32_le
```

Neither encoding uses fixed whole-block offsets. Versions other than 10/11 are
explicitly unsupported; no legacy CryptoNight or unreviewed future-version
behavior is claimed. Merkle-root computation, full block parsing and transaction
serialization are outside this proof-verifier assignment. A future node adapter
must obtain/check those inputs and bind the correct template and network target.

## Cross-check evidence and limits

Pinned official source: Swap v3.4.1,
`0e0cad7ed34420fb7132f1f100d0d42ddd6f1b6e`.
[Admission record](../third_party/README.md) documents files and licenses.

- The original `Cuckaroo29S` class is compiled unchanged as a test oracle.
  Differential cases cover raw header lengths 0/1/75/83/251, nonce 0/1/0x01020304/
  UINT32_MAX, block64 boundaries including offsets 62/63/64 and the highest
  29-bit edge, malformed orders/duplicates/ranges and invalid-cycle sentinels.
- The exact official `get_block_hashing_blob` function is compiled with a narrow
  adapter supplying the already computed root/count and serialization helpers.
  Cases compare v10/v11 and count-varint boundaries. This tests that function's
  byte assembly, **not** official Merkle calculation or a full daemon build.
- The exact official 64-bit difficulty multiplication/carry check is compiled
  and compared. The full 128-bit node path uses Boost multiprecision and the
  enabled `FORCE_FULL_128_BITS` formula; Python exact integers independently
  model that formula and sentinel distinction across target boundaries and
  deterministic randomized cases. The full Boost/daemon path was not compiled.
- Production and reference oracle share the admitted BLAKE2 C implementation.
  Python hashlib checks digest bytes independently at single/multiple-block
  boundaries. The C++ graph/cycle code is separate from the oracle.
- Synthetic endpoint graphs exercise full-cycle, disconnected/short-cycle,
  branch and dead-end topology. They are not header-derived PoW proofs.

Observed development check: Debian 12 x86-64, GCC 12.2, CMake/CTest 3.31.6,
Python 3.11.2, Debug build. Component suite: **608 C++ assertions passed**;
independent hash/arithmetic/CLI suite: **204 assertions passed**. These are
correctness checks, not miner performance measurements. Full acceptance is
**2 tests passed, 1 positive-fixture gate failed**. No actual valid proof was
verified end to end, and no Windows, GPU, pool or live-node qualification ran.

Required next action is documented in [fixtures/README.md](../tests/fixtures/README.md):
obtain and retain an attributable full-size positive vector, cross-check its
cycle/hash against the official oracle, run nonce/edge/target mutations and a
successful CLI invocation, then update these results. Do not begin GPU work or
mark Phase 1A complete before this gate passes.

## Phase 1B branch note

Phase 1B adds two reduced solver test suites and the shared `sipblock64` primitive.
The existing 608 C++ and 204 independent assertions were rerun successfully,
alongside 227 solver and 20 offline solver-CLI assertions: four applicable suites
pass. The historical mainnet-positive gate remains unmodified and was explicitly
excluded from that run, not passed. The synthetic fixture is documented in
[CPU-SOLVER.md](CPU-SOLVER.md); it is not evidence for accepting a mainnet proof.
