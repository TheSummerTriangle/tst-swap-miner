# Native code

`consensus/` implements the C++20 CPU verifier and byte/text codecs; `solver/`
contains the bounded CPU graph-search reference; `stratum/` implements the
protocol state machine and loopback runner; `cli/` contains `tst-verify`,
`tst-solve` and `tst-session`. Public APIs: `include/tst/`.
See [VERIFIER.md](../docs/VERIFIER.md) and [CPU-SOLVER.md](../docs/CPU-SOLVER.md).
The mainnet positive-fixture gate remains open. The pool mock is a bounded development tool; there is no public
transport, production job scheduler or GPU backend. See [STRATUM.md](../docs/STRATUM.md).
