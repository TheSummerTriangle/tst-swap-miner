<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Aurel Advanced Telemetry Installer (A2 / lightweight distribution)

**Status:** optional, Linux x86_64/aarch64 private installation. The default
online path resolves and authenticates the official standalone NVIDIA NVAPI
Debian package (`libnvidia-api1`, approximately 368-416 KB where published)
instead of downloading an entire NVIDIA `.run` driver archive (typically
400-550 MB). CPU-only integrity, authentication, extraction and loading tests
pass (AUREL-002-R1 security/acquisition hardening and R2 final robustness
corrections applied); enabled-by-default behavior is unchanged and physical
sensor coverage remains per-device qualification.

## Purpose and boundary

Aurel supplements NVML with optional NVIDIA NVAPI hotspot and
memory-junction readings. Only authoritative memory-junction telemetry from the
exact qualified device/driver pairing can arm Guardian's automatic VRAM
protection; hotspot, display-only and unqualified-driver readings never become
safety-authoritative. It never replaces NVML or board-energy accounting.
Missing/unsupported Aurel telemetry never prevents NVML telemetry, Guardian or
mining from operating. WSL2 is detected separately from native Linux and is not
eligible for native Linux library resolution or qualification.

The installer helper is shipped with TST Swap Miner. **No NVIDIA driver, binary or
proprietary library is redistributed in the repository or release package.**
At explicit user consent it authenticates NVIDIA's official repository
metadata, resolves the exact driver-version package, verifies the package
SHA-256, extracts only the unmodified `libnvidia-api.so.1` and the applicable
NVIDIA copyright notice, and installs them into a private per-user directory.

NVIDIA's license terms and GPL-3.0-or-later distribution obligations were
reviewed at the boundary level: TST does not bundle or redistribute NVIDIA
libraries. Redistribution of an extracted NVIDIA binary in any TST artifact
requires a separate accepted licensing determination and supervisor approval.
Users install the library only for their own use on their own NVIDIA driver.
The extracted `/usr/share/doc/libnvidia-api1/copyright` notice (which includes
the NVIDIA Driver License Agreement and packaging notice) is preserved
unmodified next to the private library.

No sudo/root, driver replacement, kernel-module modification, system package
installation, system-wide library change or reboot is used. Windows continues
to load `nvapi64.dll` from trusted System32 only; the installer never downloads
an arbitrary Windows DLL.

## Acquisition hierarchy

`--install-advanced-thermal` (and the setup wizard) follows this deterministic
order. No package download occurs while an existing compatible library is
available.

1. **Trusted system NVAPI** (`inspect_system_library` trusted absolute paths).
   If available, installation is skipped.
2. **Existing verified private Aurel installation** matching the current
   architecture and exact driver version. If verified, installation is skipped.
3. **Explicitly provided verified offline package** supplied with
   `--advanced-thermal-package PATH --advanced-thermal-sha256 HEX`. Both
   official `.run` and authentic `.deb` artifacts are accepted; the SHA-256 is
   the trust anchor and the extracted ELF must match the installed driver and
   host architecture.
4. **Exact-version standalone official NVIDIA Debian package**. The resolver
   authenticates the official NVIDIA repository (`InRelease` signed by a pinned
   NVIDIA identity), verifies the signed `Packages.gz` index, selects an exact
   upstream driver-version match for the host architecture, obtains its size
   and SHA-256 before downloading, verifies both, and extracts safely.
5. **Existing official NVIDIA `.run` fallback** only after informed consent.
   Interactive setup displays the expected archive size when reliably known and
   requires a separate explicit confirmation. Noninteractive CLI installation
   **never** falls back silently: it fails closed with an explanation unless
   `--advanced-thermal-run-fallback` is supplied explicitly.

Neither path executes the NVIDIA installer, `apt`, `dpkg -i`, maintainer
scripts, or any package control script.

## User workflows

Noninteractive CLI commands (routed by both launchers to the CPU-only CLI):

```text
./tst-swap-miner --check-advanced-thermal
./tst-swap-miner --install-advanced-thermal
./tst-swap-miner --install-advanced-thermal --advanced-thermal-run-fallback
./tst-swap-miner --remove-advanced-thermal
```

- `--check-advanced-thermal` is read-only and reports driver/GPU detection,
  system NVAPI availability, verified private installation status, package
  resolution/availability and authenticated metadata, probe state, and whether
  hotspot and memory-junction sensors are genuinely supported or unsupported.
  It works without a driver; driverless checks stay local and perform no
  network request. When a driver is present and no compatible library exists it
  may fetch authenticated repository metadata (not the package) to report the
  exact package size and availability. It never downloads when a compatible
  system or verified private library is already available.
- `--install-advanced-thermal` is an explicit noninteractive consent. It checks
  existing availability first, then attempts the authenticated lightweight
  package. If that package is unavailable it fails safely with a reason and
  appropriate recovery guidance. On Windows it reports that trusted System32 NVAPI
  is used and performs no download. Offline packages are first copied into a
  private, exclusively created staging artifact; authentication, format checks
  and extraction all operate on that same staged copy, never on the original
  pathname after the initial secure open.
- `--install-advanced-thermal --advanced-thermal-run-fallback` is a **separate
  explicit consent** for the larger official `.run` archive. TST discloses the
  expected archive size (via a bounded HEAD request when available) before
  downloading. Without this flag the CLI never downloads a `.run` archive.
  Connectivity and proxy failures stop acquisition before a large fallback
  transfer and are reported with their specific reason.
- `--remove-advanced-thermal` removes only the private application-owned
  installed library/manifest tree and is idempotent. It preserves the
  authenticated acquisition cache and its `Metadata-Date` rollback state, so a
  later install can reuse verified cache without deleting an active cache lock
  inode. It never touches system libraries or drivers.
- Offline explicit install from an already downloaded official package is
  available with
  `--install-advanced-thermal --advanced-thermal-package PATH --advanced-thermal-sha256 HEX`.
  For `.run`, the SHA-256 must be NVIDIA's published `.sha256sum` digest. For
  `.deb`, the SHA-256 must be the authenticated package digest (for example the
  SHA-256 from NVIDIA's signed `Packages.gz` entry). The offline package is
  never downloaded and no repository metadata is fetched.

The Mocha `--setup` wizard step shows actual GPU/driver/NVAPI detection,
official lightweight package availability, package size, repository metadata
overhead, "Private / Rootless" installation and "None" system changes. On
missing library it offers explicit install consent with the authenticated
package source, signer fingerprint and sizes; progress is reported as
`Resolving official package`, `Authenticating repository`, `Downloading
package`, `Verifying integrity`, `Extracting NVAPI`, `Validating compatibility`
and `Probing thermal capabilities`. If the lightweight package is unavailable
the reason is explained; a separate large-download fallback screen discloses the
expected `.run` size (when reliably reported) and requires a separate `y`
consent. DNS, proxy, connection, TLS and timeout failures instead retain their
specific reason and offer troubleshooting and the authenticated offline option
on the existing consent/outcome screens. The wizard carries cumulative acquisition accounting across the whole
transaction: initial availability/status resolution, the installation
transaction's repository resolution and failed/partial attempts, the bounded
`.run` HEAD size probe, explicit fallback consent/decline, checksum retrieval,
explicitly authorized `.run` download, and cache reads/writes. A declined or
interrupted fallback still accounts for everything performed before it; a
successful installation records the cumulative totals in its manifest without
double-counting requests, historical installation provenance, or cached
artifacts. Setup continues normally on failure or skip and persists
`observatory.advanced_thermal` only when a genuine capability probe succeeds.

## Official NVIDIA repository trust chain

The lightweight resolver uses the official NVIDIA CUDA repository metadata:

```text
Pinned trusted NVIDIA signing identities (embedded keyring + PINNED fingerprints)
        |
   Signed InRelease (gpgv, pinned fingerprints, expiry/revocation status checks)
        |
Authenticated SHA-256 + size of Packages.gz (from signed InRelease)
        |
   Packages.gz (size + SHA-256 verified, bounded gzip decompression)
        |
Exact driver/architecture/package stanza match (libnvidia-api1, amd64/arm64)
        |
Package URL + expected size + SHA-256 (determined before download)
        |
   Downloaded .deb (size + SHA-256 verified)
        |
   Bounded .deb extraction (ar + xz stream + safe tar parser)
        |
Verified private library (ELF class/type/machine + exact driver string)
```

Repository targets (exact official endpoints; no HTML listing scraping):

| Host architecture | Repositories (in order) | Debian architecture |
| --- | --- | --- |
| `x86_64` | `developer.download.nvidia.com/compute/cuda/repos/debian13/x86_64`, then `debian12/x86_64` | `amd64` |
| `aarch64` | `developer.download.nvidia.com/compute/cuda/repos/debian13/sbsa`, then `debian12/sbsa` | `arm64` |

Pinned signing identities (the embedded binary keyring contains only these two
public keys; it is derived from NVIDIA's official `cuda-keyring_1.1-1_all.deb`
packages and never downloaded at runtime):

| Identity | Fingerprint | Source keyring package SHA-256 |
| --- | --- | --- |
| `cudatools <cudatools@nvidia.com>` (legacy; Debian 12) | `EB693B3035CD5710E231E123A4B469963BF863CC` | ubuntu2204 keyring `d93190d50b98ad4699ff40f4f7af50f16a76dac3bb8da1eaaf366d47898ff8df` |
| `Kitmaker (Debian 13 Trixie) <kitmaker@nvidia.com>` (rotated; Debian 13) | `02182E60104FCDC26EAE1B8597A5D4CB8793F200` | debian13 keyring `d0d4ef986a44400f9db33c600ef33a985175e7cc63d805a10e1839c7a1e78f5f` |

NVIDIA rotated its Debian 13 repository signing key in 2025; accepting only the
legacy key would reject current metadata, and accepting any key from the
repository directory would weaken trust. Both official keys are therefore
pinned independently and bound to their observed repository families (below).
`gpgv` checks the signature and its status output is parsed for `VALIDSIG` plus
expiry/revocation/error markers; the fingerprint must match the exact pinned
identity for that repository family. Unknown keys or cross-family identities
fail closed with an actionable key-rotation diagnostic. Missing `gpgv` or `gzip` produces a clear
`verification_helper_unavailable` diagnostic and a safe failure (or skip), never
a reduction in verification strength.

Additional resolver protections:

- **Repository identity and signing binding:** `Origin: NVIDIA`,
  `Label: NVIDIA CUDA` and the expected repository `Architecture` must match.
  NVIDIA's observed repository signing policy binds the Debian 13 family
  (`debian13/x86_64`, `debian13/sbsa`) to the rotated key
  `02182E60104FCDC26EAE1B8597A5D4CB8793F200` and the Debian 12 family
  (`debian12/x86_64`, `debian12/sbsa`) to the legacy key
  `EB693B3035CD5710E231E123A4B469963BF863CC`. The signed metadata published by
  NVIDIA does not carry a signed distro-codename field; this observed
  signer-to-family binding plus URL/architecture checks rejects
  cross-repository substitution. A future NVIDIA key rotation requires a
  fail-closed TST Swap Miner update rather than auto-trusting a new key.
- **Transfer isolation:** curl is invoked with `--disable` as its first
  argument (no implicit `.curlrc`/config loading) and with a sanitized
  environment containing only a fixed PATH, LC_ALL and an optional validated
  `https_proxy` value. Redirects are **not followed**; all official NVIDIA endpoints
  currently answer directly with HTTP 200, so any 3xx response is rejected and
  the `Location` destination is never contacted. Only HTTPS is permitted
  (`--proto =https --proto-redir =https`, `--max-redirs 0`).
- **Hard resource containment:** independent of curl version,
  `Content-Length`, or chunked transfer encoding, the parent process reads
  response body and response headers through bounded pipes, writes at most the
  configured body limit to a private `O_EXCL|O_NOFOLLOW` output file, enforces
  a header-byte bound, and kills/reaps the curl process group when either bound
  or the parent deadline is exceeded. Incomplete output is removed on every
  failure; authenticated size/SHA-256 checks remain authoritative. Response
  bodies, response headers and observed lower bounds on interrupted transfers
  are accounted separately (see below).
- **Freshness, expiration and rollback:** the signed `Date` must not be more
  than 7 days old or more than 24 hours in the future. If signed `Valid-Until`
  is present, metadata past that timestamp is rejected as expired. A signed
  cache timestamp (`Metadata-Date`) and the cached signed metadata timestamp are
  used as rollback baselines; a newer concurrent cache update is protected by
  an advisory file lock and is never overwritten by an older in-flight fetch.
  A fresh cacheless host cannot distinguish a signed replay that is still
  inside the freshness window without prior state; after the first cache write
  the monotonic signed-date state rejects older metadata even within that
  window (documented limitation).
- **Package selection:** only `Package: libnvidia-api1`, exact upstream driver
  version equality (Debian revision separated, e.g. `620.70.10-1` has upstream
  `620.70.10`, revision `1`), matching architecture, and exact filename
  `libnvidia-api1_<version>_<arch>.deb` are accepted. Highest numeric revision
  is selected deterministically if multiple revisions exist; duplicate or
  conflicting entries are rejected as ambiguous. Adjacent driver versions are
  never substituted.
- **Index parsing:** strict field/line bounds, duplicate-field and duplicate
  filename rejection, safe filenames, digest validity and package size bound
  are enforced before download.
- **Bounds:** `InRelease` <= 256 KB, compressed `Packages.gz` <= 8 MB,
  decompressed index <= 32 MB, `.deb` <= 16 MB, decompressed `.deb` tar stream
  <= 128 MB, library <= 128 MB, license notice <= 1 MB, with bounded process
  timeouts and bounded memory/dictionary use (`xz --memlimit=64MiB
  --threads=1`).
- **Verified cache:** optional per-user cache under
  `$XDG_CACHE_HOME/tst-swap-miner/aurel/` (fallback `~/.cache/tst-swap-miner/aurel/`)
  stores authenticated `InRelease`/`Packages.gz`, `Metadata-Date` rollback
  state and a package keyed by its SHA-256. Every reuse re-verifies
  signature/hash/size/ownership/mode; tampered or untrusted cache entries are
  rejected and re-fetched (or fail closed when the network is unavailable).
  Cache updates use atomic writes and an advisory `flock` lock with monotonic
  signed-date checks. Ordinary private-library removal does not delete or
  re-create cache lock paths, cache artifacts, or rollback state. Cache
  utilization (`metadata_cache_hit`,
  `metadata_download`, `package_cache_hit`, `package_download`,
  `cache_rejected`, `none`) and cache read/write bytes are recorded in
  manifests and reports.
- **Tool trust:** `gpgv`, `gzip`, `xz`, `zstd` and `curl` are located only from
  trusted absolute paths with ownership/mode/executable validation and trusted
  ancestor directory checks (no world/group-writable parent path, no shell
  interpolation, minimal environment); deterministic tests may inject explicit
  executable paths. Temporary staging directories are created under a
  validated temp ancestor with `mkdtemp`/0700 and revalidated. Private
  installation/removal operations share a per-user advisory lock to avoid
  concurrent tree races.

## Safe Debian package extraction

The `.deb` path never installs or executes the package. It parses only the
outer `ar` archive (requiring `debian-binary` = `2.0\n`, `control.tar.xz` and
`data.tar.xz`; other compression formats or malformed/duplicate members are
rejected), copies only the authenticated `data.tar.xz` member to a private
staging file, decompresses it with the trusted `xz` binary through a bounded
pipe, and parses the tar stream directly:

1. Only regular files, directories and safe in-archive relative symlinks are
   permitted; absolute paths, traversal, control characters, hardlinks,
   duplicate members, malformed checksums and unsupported member types are
   rejected.
2. Symlinks are never created on the filesystem. Legitimate in-archive
   symlinks are resolved inside the authenticated archive with depth/loop and
   root-escape checks.
3. Only the exact architecture library member
   (`usr/lib/<triplet>-linux-gnu/libnvidia-api.so.1`) or a safe symlink to a
   regular member and `usr/share/doc/libnvidia-api1/copyright` are extracted,
   to flat predetermined destination names with `0600` mode; partial files are
   removed on failure.
4. The extracted library is validated as a 64-bit little-endian shared ELF for
   the host architecture carrying the exact driver version string. The original
   bytes are preserved (SHA-256 recorded).
5. Extraction reuses the A1 private installation state machine: private
   `0700` data directories, `0600` files, ownership/mode/symlink checks,
   atomic staging/rename, `fsync`, manifest write and rollback preserving any
   previous verified installation on failure.
6. Offline `.deb` and `.run` inputs are securely opened once with
   `O_NOFOLLOW|O_NONBLOCK`, immediately `fstat`-validated as regular non-symlink
   files (FIFO/named-pipe, UNIX socket, directory and symlink inputs are
   rejected without blocking, consuming pipe content or creating staging
   artifacts), copied into a bounded private exclusively created staging
   artifact, authenticated (size/SHA-256/format/ELF) on that staged copy, and
   extracted only from that same staged copy (with inode/size/mtime identity
   rechecks before extraction). The staging artifact is removed on success and
   failure. Online acquisition already stages downloads into an exclusive
   private temporary file and does not duplicate the package bytes.

## Private application directory and manifests

Linux installation root:

```text
$XDG_DATA_HOME/tst-swap-miner/aurel/          (fallback: ~/.local/share/tst-swap-miner/aurel/)
  manifest.json                          0600, schema tst-aurel-install-v2
  versions/<architecture>/<driver>/      0700
    libnvidia-api.so.1                   0600, unmodified official ELF
    copyright                            0600, .deb copyright/license notice
    LICENSE / README.txt                 0600, .run notices when applicable
    manifest.json                        0600, versioned record
```

Schema v2 manifests record: architecture, exact driver version, driver stack,
package filename/format/version/revision/bytes/SHA-256, extracted library
relative path and SHA-256, preserved notice paths, `acquisition_method`
(`official_nvidia_standalone_deb`, `offline_deb`,
`official_nvidia_run_fallback`, `offline_run`), official `source_url`,
`repository_identity`, `repository_url`, `signing_key_fingerprint`,
`signing_key_uid`, `repository_metadata_bytes` (authenticated metadata artifact
bytes ultimately used), `metadata_network_bytes` (all metadata response body
bytes across attempts), `total_network_bytes` (all HTTP response body bytes
observed across attempts, including failed/partial attempts), and when
available: `application_payload_bytes` (successfully authenticated package
payload downloaded this invocation; 0 on cache-only install),
`network_header_bytes`, `network_transport_bytes` (response headers + decoded
response body observed by the parent; TLS/TCP/IP framing is not measurable and
is not claimed exact), `transport_overhead_bytes`
(`network_transport_bytes - application_payload_bytes`),
`failed_attempt_bytes`, `cache_read_bytes`, `cache_write_bytes`,
`network_accounting_complete` (false means observed lower bound, not an exact
total), `installation_duration_ms` (real wall-clock duration),
`cache_utilization`, `fallback_reason`, `installation_status`
(`installed_private`) and a `probe` object recording genuine capability
results (`state`, `reason`, `hotspot_supported`, `memory_junction_supported`,
`capability_mask_known`, `capability_mask`). CLI status and install results
separately print historical installation provenance and network/cache
accounting consumed by the current invocation (for example, an
already-installed skip reports zero current network while preserving manifest
provenance, and wizard-initiated installations record cumulative transaction
accounting as described above).

Existing A1 schema-v1 manifests remain accepted without migration; they are
reported as `legacy_v1` acquisition with unknown cache metadata. Tampered
hashes, notices, paths, ownership/modes or malformed JSON fail closed and are
never loaded. Removal cleans only the private data root; the authenticated
cache and its rollback state are preserved.

## Capability honesty

A loaded library is not proof of genuine hotspot or memory-junction support.
After installation the provider probes the actual capability mask and mapped
channels. Unsupported devices, unknown architectures, Ada/Blackwell without a
qualified mapping, community drivers and unavailable sensors are reported as
unsupported/display-only; TST does not assume the reference host Ampere channel mappings
apply to other cards. Guardian uses its NVML sensors plus only authoritative
memory-junction telemetry from exact qualified device/driver pairs for automatic
VRAM protection; unqualified or display-only readings cannot arm it.

## Troubleshooting

For networks requiring an HTTPS destination proxy, configure `https_proxy` or
`HTTPS_PROXY` in the environment used to launch the miner. A nonempty
lowercase value takes precedence. Aurel accepts explicit `http://` (CONNECT)
and `https://` proxy URLs with a DNS hostname, IPv4 address or bracketed IPv6
address, an optional port, optional URL-encoded user credentials, and an
optional trailing slash. Values are limited to 2048 bytes. Other proxy
variables (including ALL_PROXY and NO_PROXY), curl configuration, CA overrides
and library-loader variables are excluded from the helper environment.
An invalid selected value fails before starting curl. Proxy credentials are
passed only in the isolated child environment; diagnostics use fixed messages
and numeric error codes. TLS validation applies to NVIDIA HTTPS endpoints and
TLS-to-proxy connections. Use a trusted operator-configured proxy. HTTP CONNECT proxies can receive
Basic proxy authentication over the unencrypted first hop; an HTTPS proxy
protects that hop with TLS.

- `download_dns_failed` / `download_proxy_dns_failed`: check DNS for the
  NVIDIA endpoint or proxy, respectively. Set or correct the HTTPS proxy and
  restart setup if required.
- `download_proxy_invalid` / `download_proxy_authentication_failed` /
  `download_proxy_connection_failed`: check URL syntax, proxy credentials,
  host/port and CONNECT access to official NVIDIA endpoints.
- `download_connection_failed` / `download_tls_failed`: check network access,
  system clock, trusted CA certificates and proxy policy. Connectivity failures
  (including timeout) stop automatic fallback selection even when the large
  download was authorized. Restore connectivity or use offline installation.

For offline installation, obtain the exact official NVIDIA package and its
independently authenticated SHA-256 on a connected trusted machine. For a
Debian package, verify NVIDIA's pinned repository signing identity, the signed
InRelease metadata and the Packages.gz digest and take the matching package's
SHA-256 from that authenticated index. For a .run archive, obtain the
corresponding official NVIDIA HTTPS checksum. Transfer the package and digest
securely. A digest computed only from the received package does not establish
its authenticity. The installer verifies the supplied digest against its
private staged copy before extraction.

Use an owned, readable regular file without group/world write permission.
For a trusted private copy, remove group/world write permission with
`chmod go-w PATH` (or restrict to your user with `chmod 600 PATH`), then run:

```sh
./tst-swap-miner --install-advanced-thermal --advanced-thermal-package PATH --advanced-thermal-sha256 HEX
```


- `driver_identity_unavailable`: no official NVIDIA driver version could be
  read (check `/proc/driver/nvidia/version` or `/sys/module/nvidia/version`).
- `lightweight_package_unavailable`: the authenticated repository metadata did
  not publish `libnvidia-api1` for the exact installed driver version. TST
  does not substitute adjacent versions. Use the offline package option with an
  official `.deb` and authenticated SHA-256, or explicitly opt into
  `--advanced-thermal-run-fallback` after reviewing the disclosed size.
- `verification_helper_unavailable`: install `gpgv`/`gzip` (metadata
  authentication/decompression) or use the offline package option. TST never
  falls back to unauthenticated metadata.
- `repository_signature_invalid`: signature failure, expired/revoked key or an
  unrecognized key (possible NVIDIA key rotation; update TST Swap Miner). Check the
  system clock and HTTPS connectivity.
- `repository_metadata_stale` / `repository_metadata_rollback`: the signed
  repository timestamp failed freshness/rollback checks; verify clock and
  repository state, or use an offline authenticated package.
- `package_version_unavailable` / `package_integrity_mismatch`: no exact match
  or downloaded bytes failed size/SHA-256 verification; no library was
  installed and any previous verified installation was preserved.
- `download_limit_exceeded` / `download_headers_exceeded` / `download_timeout`:
  the parent-side hard body/header/timeout bound terminated and reaped the
  downloader and removed incomplete output; accounting is marked incomplete
  (observed lower bound) rather than exact.
- `download_redirect_rejected`: an HTTP redirect was returned; redirects are
  never followed (official endpoints return 200 directly). The destination is
  never contacted.
- `download_content_length_mismatch`: response body length disagreed with a
  declared `Content-Length`; incomplete output removed.
- `repository_metadata_expired`: signed `Valid-Until` has passed.
- `package_changed_during_verification`: the staged package identity changed
  between authentication and extraction; installation rejected.
- `private_directory_unsafe` / `package_untrusted`: private paths/files must be
  owned by the current user (or trusted root ancestor), not group/world
  writable and contain no symlink substitution; offline source must open as a
  regular non-symlink owned file.
- `--check-advanced-thermal` remains safe without a driver and never downloads
  when a compatible system/private library is already available.

## Verification

CPU tests cover repository signature verification (valid/invalid/expired/
revoked/untrusted/multiple signatures), per-family signing identity binding and
cross-repository substitution, signed `Valid-Until` expiry, metadata
freshness/rollback and concurrent cache update, package index
malformed/ambiguous/conflicting entries, exact driver/architecture selection,
tampered/truncated metadata and cache, missing helpers, network failures,
malicious `.deb` archives (traversal, absolute paths, hardlinks,
unsafe/looping symlinks, duplicate members, malformed checksums, truncation,
interrupted decompression, oversized members, wrong ELF identity, unsupported
compression), offline immutable staging races (replacement after open/after
authentication, truncation, symlink substitution, staging cleanup), offline
`.deb` and `.run` installation, rollback, corrupt manifests, legacy v1
compatibility, noninteractive fallback refusal, explicit fallback consent,
aggregate acquisition/transport accounting, CLI/launcher dispatch, driverless
behavior, setup wizard PTY flows, diagnostics provenance/redaction and
Guardian/Observatory regressions. A real-curl local TLS adversarial suite
covers hard body/header limits, missing/incorrect `Content-Length`, interrupted
and stalled transfers, exact-limit success, hostile `.curlrc` (`--disable`
first) and proof that unauthorized redirect destinations are never contacted.
Physical GPU sensor qualification is separate (see
`research/aurel-002/PHYSICAL-QUALIFICATION.md`).
