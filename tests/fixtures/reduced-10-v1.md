# Reduced synthetic fixture — not mainnet

Generated on 2026-12-03 by TST's single-thread incremental CPU reference solver,
based on Tromp's licensed graph-search algorithm and Swap key/edge generation.

- Seed: 0, encoded as little-endian uint64 after ASCII
  `TST Miner synthetic Cuckaroo29s v1`.
- Search nonce: **18**, appended big-endian uint32 by the verifier.
- Edge bits: **10**, cycle length: **32**.
- Data: [reduced-10-v1.txt](reduced-10-v1.txt), three lines: seed, nonce, edges.
- Generation command: `tst-solve --run --seed 0 --edge-bits 10 --graphs 64`.
  This one bounded run completed 64 graphs and actually found two cycles; the
  first was retained here. The raw receipt is retained in the original
  development repository (see [Provenance](../../docs/PROVENANCE.md)).
- Replaying this specific graph produces the recorded candidate deterministically.
  CTest verifies it with the official Swap v3.4.1 algorithm compiled with only
  `EDGEBITS` changed from 29 to 10. Original upstream source/revision and exact
  modifications are recorded in [the admission note](../../third_party/README.md).
- The **unmodified 29-bit official consensus verifier rejects this proof**.
  Duplicate-edge and wrong-nonce mutations fail the reduced oracle as well.

These are observed generated data and test results, not an invented or
historical blockchain vector. No node was queried and no full-size graph was
searched. **Never describe this as a positive mainnet proof or use it to satisfy
Phase 1A acceptance.**
