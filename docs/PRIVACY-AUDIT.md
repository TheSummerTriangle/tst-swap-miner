<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# DIST-001 public-history privacy audit

**Status:** audit complete (D10); publication decision remains with the
supervisor. No repository visibility change, history rewrite, force-push or
secret was performed. This report uses sanitized categories and locations only;
matched values are not repeated.

Tooling: `tools/privacy_audit.py` scans the HEAD tracked tree and all reachable
Git history, emitting only category, severity, location, count and a truncated
SHA-256 fingerprint of any matched value. Campaign evidence is recorded in the
DIST-001 receipt.

## Summary

| ID | Category | Severity | Current tree | Reachable history | Disposition |
| --- | --- | --- | ---: | ---: | --- |
| PRIV-001 | Private IPv4 endpoint literal | **High** | 1 | 1 | Current-tree occurrence in a historical deployment receipt (`docs/receipts/2026-12-14-mocha-2.1-deploy/README.md`, value redacted), persisted in historical commit `c9d0375ae5399abc899456424eb574d777260206`. Removed from corresponding-source archive by exclusion of `docs/receipts/`. Recommend supervisor-approved current-tree redaction with evidence-manifest update; do not rewrite history unilaterally. |
| PRIV-002 | Personal absolute Linux home path | **High** | 3 | 3 | Historical Sentinel sanitizer result JSON files under `docs/receipts/` contain a local workspace path (value redacted; commits `1e9bc80a…`, `133b339…`). Excluded from corresponding-source archive. Recommend redaction or explicit supervisor acceptance; preserve original evidence hashes only if accepted. |
| PRIV-003 | Private evidence-store reference | **High** | 16 | 23 | Historical receipts and `docs/PRODUCTION-HANDOFF.md` reference private evidence-store relative locations (values redacted). Both paths are excluded from the corresponding-source archive; packages never include them. Recommend sanitized public docs/edition or supervisor acceptance before public mirror. |
| PRIV-004 | Credential-like assignment literals | High → **Low / false positive** | 4 | 5 | `include/tst/stratum.hpp` default literal `test-only` plus synthetic test canaries/placeholders. No real credential found; classified as synthetic placeholder by the scanner. |
| PRIV-005 | Internal workstation/hostname aliases | **Medium** | 125 | 204 | Documentation references to internal machine aliases (values redacted). Not endpoints or credentials; access-controlled LAN/SSH details are not present. Recommend either acceptance as project history or a scoped docs sanitization before broad public distribution. |
| PRIV-006 | Worker/login identifier candidates | **Medium** | 10 | 22 | Mostly public CLI placeholders (`WALLET`/`WORKER`/`HOST:PORT`, classified Low) plus one historical qualification worker login in `research/x10.17-relay/LINUX-BUILD.md` (value redacted). Recommend redaction/acceptance review. |
| PRIV-007 | Synthetic test fixtures | **Low / accepted** | 12 | 18 | RFC1918 test endpoints, example home paths and synthetic GPU UUIDs in `tests/` are intentional test inputs for private-LAN/redaction/UUID behavior, not real infrastructure or hardware. |
| PRIV-008 | Unintended binary files | **Low / review** | 2 | 2 | Two PNG dashboard screenshots in `docs/receipts/2026-12-14-observatory-2/` (272,063 and 200,295 bytes), intentional UI evidence images; not executables/archives. No ELF, PE, ZIP, tar, PDF or archive is tracked in HEAD. Excluded from corresponding-source archive via receipt exclusion. |
| PRIV-009 | Loopback/`localhost` references | **Informational** | 161 | 211 | Expected local-only defaults, tests and documentation. |

## Credentials, wallets and raw logs

- **Critical secrets:** zero private keys, zero GitHub tokens, zero AWS keys and
  zero real password literals found in HEAD or reachable history.
- **Wallet data:** no seed/private key/wallet file or real receiving address is
  tracked; examples use placeholders or synthetic canaries.
- **GPU UUIDs:** only synthetic test fixture UUIDs were found.
- **Raw logs:** no raw log, pool payload, blockchain/LMDB database, release
  binary or wallet file is tracked; historical receipts contain summaries/hash
  manifests only.
- **New DIST-001 files:** scanned and free of private paths, endpoints, personal
  values and binaries except the documented documentation text.

## Safe publication strategy (for supervisor review)

1. **Do not rewrite shared Git history, force-push or change visibility** as part
   of DIST-001. The audit records historical residue so the supervisor can make
   an explicit publication decision.
2. **Current-tree redaction options (supervisor decision):**
   - Redact PRIV-001/002/003 values in a narrowly scoped docs/privacy commit and
     update the affected public receipt checksum manifests, or
   - Publish a sanitized release/documentation edition while retaining original
     evidence privately. Existing Sentinel evidence was preserved unchanged in
     this campaign.
3. **Distribution exclusion already implemented:** `tools/make_source_archive.py`
   excludes `docs/receipts/` and `docs/PRODUCTION-HANDOFF.md` from the release
   corresponding-source archive, and binary packages contain only source-built
   executables, README, licenses and manifests. Verify with
   `tools/verify-release.py` before any publication.
4. **Existing history acceptance:** if the repository is already public, the
   supervisor should record whether PRIV-001/002/003 historical occurrences are
   accepted as non-secret provenance residue or require a separate approved
   remediation process. No exposed credentials were found, so no rotation is
   indicated by this audit.
5. **Ongoing control:** run `tools/privacy_audit.py` plus the secret scan from
   `docs/PARTICIPATION.md` before every future push; review any new High finding
   before commit.

## DIST-001B sanitized public export and actual-archive scan

The historical repository findings above remain unchanged and remain
publication blockers until the supervisor decides on current-tree redaction or
acceptance; history was not rewritten and visibility was not changed.

The release corresponding-source archive is now a **sanitized public export**
rather than a raw worktree copy:

- Repository blobs are read from the committed Git tree (`git archive HEAD`)
  with a clean-worktree requirement; mutable worktree files are never packaged.
- `docs/receipts/` and `docs/PRODUCTION-HANDOFF.md` are excluded as non-build
  historical evidence.
- Non-build documentation and JSON evidence exports have private IPv4 endpoint
  literals, personal home paths, private evidence-store references, machine
  aliases and non-placeholder CLI credential arguments replaced with explicit
  redaction placeholders. Source, library and license/notice bytes are not
  rewritten (preserving corresponding-source identity and modes).
- `tools/verify-source-archive.py` scans the **actual extracted archive**
  recursively and rejects symlinks, unexpected files, inventory mismatches,
  missing required notices, directory-prefix coverage shortcuts, and Critical/
  High privacy residue or Medium documentation residue. The generated archive
  passes with 0 blocking and 0 documentation findings; remaining Medium
  findings are known internal machine aliases in preserved source-code comments
  and qualification/source files, not endpoints or credentials.
- Original private evidence and historical receipt files are preserved
  privately/unchanged in the repository; the public export does not remove any
  required corresponding source or license/notice file.
