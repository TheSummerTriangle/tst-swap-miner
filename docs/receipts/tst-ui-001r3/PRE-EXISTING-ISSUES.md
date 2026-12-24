# Pre-existing issues found during UI-001 audit/R3 (not changed by R3)

None of these was introduced by the console branches; each stays out of R3 scope.

1. **`setup-wizard-aurel` fails** at base `c530146` and at head: "reliable VRAM
   junction did not arm automatic Guardian protection" (`tests/check_setup_wizard.py:705`).
   Reproduced with a fresh empty `HOME` and `env -i`; `tst-cli` does not compile
   any code touched by UI-001. Owner: thermal/setup-wizard line (MINER-THERMAL-001).
2. **`README.md` inventory hash stale on `main`** (`c530146`): `distribution-contracts`
   could not pass there. R3 refreshes the hash alongside the files it changed.
3. **BLOCK event columns shift by 1 cell at ≥100 confirmations** (MicroPool).
4. **MicroPool panels overflow width at ≤24 columns, and ASCII panel `B` at 30**;
   identical at base `7fa4934`.
5. **Miner panel headers overflow at width 20**; builder/rule code unchanged by the branch.
6. `0.999` displays as `100%` (green) — per spec §6, not a defect.
7. `partial` fixture aggregate mismatch is a fixture artifact.
8. `panel/JOB` colors (sapphire/sky) differ slightly from the spec's palette lists.
9. `setup_wizard.cpp:2011` emits a `std::filesystem::u8path` deprecation warning (4× per full build).
