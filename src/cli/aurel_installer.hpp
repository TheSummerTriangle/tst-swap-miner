// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
//
// Optional Linux Advanced Telemetry Installer. The helper downloads or reads
// an official NVIDIA driver package, verifies its authenticated identity and
// ELF identity, extracts only the unmodified libnvidia-api.so.1 and license
// texts into a private per-user directory, and never installs, replaces or
// modifies a system driver or library. Windows continues to use trusted
// System32 nvapi64.dll loading; no arbitrary DLL is downloaded.
#pragma once

#include "aurel_thermal.hpp"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tst::aurel::installer {

inline constexpr int kInstallSchemaVersion = 2;
inline constexpr int kLegacyInstallSchemaVersion = 1;
inline constexpr const char* kPrivateLibraryName = "libnvidia-api.so.1";
inline constexpr std::uint64_t kMaxPackageBytes = 1024ULL * 1024ULL * 1024ULL;
inline constexpr std::uint64_t kMaxDebPackageBytes = 16ULL * 1024ULL * 1024ULL;
inline constexpr std::uint64_t kMaxLibraryBytes = 128ULL * 1024ULL * 1024ULL;
inline constexpr std::uint64_t kMaxInReleaseBytes = 256ULL * 1024ULL;
inline constexpr std::uint64_t kMaxPackagesCompressedBytes = 8ULL * 1024ULL * 1024ULL;
inline constexpr std::uint64_t kMaxPackagesIndexBytes = 32ULL * 1024ULL * 1024ULL;
inline constexpr std::uint64_t kMaxDebTarStreamBytes = 128ULL * 1024ULL * 1024ULL;
inline constexpr std::uint64_t kMaxNoticeBytes = 1024ULL * 1024ULL;
inline constexpr std::uint64_t kMaxHttpHeaderBytes = 64ULL * 1024ULL;
inline constexpr unsigned kDownloadTimeoutSeconds = 600;
inline constexpr unsigned kExtractionTimeoutSeconds = 180;
inline constexpr unsigned kMetadataTimeoutSeconds = 45;
inline constexpr std::uint64_t kMaxRepositoryMetadataAgeSeconds = 7ULL * 24ULL * 60ULL * 60ULL;
inline constexpr std::uint64_t kMaxRepositoryFutureSkewSeconds = 24ULL * 60ULL * 60ULL;

struct Context {
    bool linux_supported = false;
    bool driver_available = false;
    bool gpu_available = false;
    std::string architecture;
    std::string driver_version;
    std::string driver_stack;
    std::string driver_api_text;
    std::string gpu_name;
    std::string pci;
};

enum class FetchKind { metadata, package, checksum, size_probe };

struct NetworkAccounting {
    bool complete = true;
    std::uint64_t requests = 0;
    std::uint64_t body_bytes = 0;
    std::uint64_t header_bytes = 0;
    std::uint64_t failed_attempt_bytes = 0;
    std::uint64_t application_payload_bytes = 0;
    std::uint64_t metadata_body_bytes = 0;
    std::uint64_t package_body_bytes = 0;
    std::uint64_t checksum_probe_body_bytes = 0;
    std::uint64_t cache_read_bytes = 0;
    std::uint64_t cache_write_bytes = 0;

    std::uint64_t transport_bytes() const { return body_bytes + header_bytes; }
    std::uint64_t overhead_bytes() const {
        const auto transport = transport_bytes();
        return transport >= application_payload_bytes ? transport - application_payload_bytes : transport;
    }
};

// Merge one acquisition stage's observed accounting into a cumulative
// transaction total. Every stage contributes its own counters exactly once;
// completeness is preserved conservatively across all stages.
void merge_network_accounting(NetworkAccounting& target, const NetworkAccounting& source);

struct PackageResolution {
    bool available = false;
    std::string state = "unknown";
    std::string reason;
    std::string detail;
    std::string architecture;
    std::string driver_version;
    std::string repository_identity;
    std::string repository_url;
    std::string repository_origin;
    std::string repository_label;
    std::string signing_key_fingerprint;
    std::string signing_key_uid;
    std::string package_filename;
    std::string package_version;
    std::string package_revision;
    std::string package_url;
    std::string package_sha256;
    std::uint64_t package_bytes = 0;
    std::uint64_t repository_metadata_bytes = 0;
    std::uint64_t metadata_network_bytes = 0;
    std::uint64_t total_network_bytes = 0;
    std::string cache_utilization;
    std::string fallback_reason;
    NetworkAccounting network;
    std::vector<std::string> notes;
};

struct FetchRequest {
    std::string url;
    std::filesystem::path output;
    std::uint64_t max_bytes = 0;
    std::uint64_t max_header_bytes = kMaxHttpHeaderBytes;
    unsigned timeout_seconds = 0;
    bool head = false;
    FetchKind kind = FetchKind::metadata;
};

struct FetchResponse {
    std::string effective_url;
    std::uint64_t content_length = 0;
    bool request_attempted = false;
    bool accounting_complete = false;
    std::uint64_t body_bytes_received = 0;
    std::uint64_t header_bytes_received = 0;
};

struct ResolverOptions {
    // Empty means the production trusted absolute tool search. Deterministic
    // tests may supply explicit executable paths.
    std::string curl_executable;
    std::string gpgv_executable;
    std::string gzip_executable;
    std::string xz_executable;
    std::string zstd_executable;
    std::filesystem::path cache_directory;
    bool use_cache = true;
    unsigned metadata_timeout_seconds = kMetadataTimeoutSeconds;
    unsigned package_timeout_seconds = 180;
    unsigned run_timeout_seconds = kDownloadTimeoutSeconds;
    std::uint64_t max_deb_package_bytes = kMaxDebPackageBytes;
    std::uint64_t max_http_header_bytes = kMaxHttpHeaderBytes;

    // Deterministic test hooks. Production callers leave these empty and use
    // the embedded pinned NVIDIA keyring and the HTTPS download transport.
    std::vector<std::string> trusted_key_fingerprints;
    std::vector<unsigned char> trusted_keyring;
    std::function<bool(const FetchRequest&, FetchResponse&, std::string&)> fetch_override;
    // Deterministic test hook called while a repository cache update lock is
    // held and before the authenticated cache artifact is written. Production
    // callers leave this empty.
    std::function<void(std::string_view)> test_cache_update_hook;
};

struct InstallOptions {
    bool allow_run_fallback = false;
    ResolverOptions resolver;
    // Cumulative accounting from earlier stages of the same interactive
    // transaction (for example wizard availability resolution and cache
    // reads). It is merged once into this invocation's accounting so final
    // installation provenance records the complete transaction.
    NetworkAccounting prior_network;
    // Interactive fallback consent hook. When set, the large .run fallback is
    // offered only after a bounded HEAD size probe and proceeds only when this
    // returns true. A declined or interrupted fallback preserves cumulative
    // accounting (including the probe) and downloads no .run archive.
    std::function<bool(std::uint64_t expected_size, std::string_view probe_error,
                       std::string_view fallback_reason)> fallback_consent;
    // Deterministic test hook invoked after a package cache write succeeds.
    // Production callers leave this empty.
    std::function<void()> test_after_package_cache_write;
};

struct Status {
    std::string state = "unknown";
    std::string reason;
    bool system_library_available = false;
    std::string system_library_reason;
    bool private_installed = false;
    bool private_verified = false;
    std::string private_reason;
    std::string architecture;
    std::string driver_version;
    std::string gpu_name;
    std::string version_key;
    std::string library_sha256;
    std::string package_sha256;
    std::string source_url;
    std::vector<std::string> notices;
    std::string acquisition_method;
    std::string package_format;
    std::string package_filename;
    std::string package_version;
    std::string package_revision;
    std::uint64_t package_bytes = 0;
    std::string repository_identity;
    std::string repository_url;
    std::string signing_key_fingerprint;
    std::string signing_key_uid;
    std::uint64_t repository_metadata_bytes = 0;
    std::uint64_t metadata_network_bytes = 0;
    std::uint64_t total_network_bytes = 0;
    std::uint64_t application_payload_bytes = 0;
    std::uint64_t network_header_bytes = 0;
    std::uint64_t network_transport_bytes = 0;
    std::uint64_t transport_overhead_bytes = 0;
    std::uint64_t failed_attempt_bytes = 0;
    std::uint64_t cache_read_bytes = 0;
    std::uint64_t cache_write_bytes = 0;
    bool network_accounting_complete = false;
    bool network_accounting_present = false;
    NetworkAccounting network;
    std::uint64_t installation_duration_ms = 0;
    std::string cache_utilization;
    std::string fallback_reason;
    std::string package_status = "unknown";
    std::string package_status_reason;
    std::string package_status_detail;
    std::string probe_state = "disabled";
    std::string probe_reason;
    bool capability_available = false;
    bool hotspot_supported = false;
    bool memory_junction_supported = false;
    std::string hotspot_reason;
    std::string memory_junction_reason;
    std::string detail;
};

struct InstallRequest {
    std::filesystem::path package_path;
    std::string expected_sha256;
    std::string driver_version;
    std::string driver_stack = "conventional_nvidia";
    std::string architecture;
    std::string pci;
    std::filesystem::path data_directory;
    std::string source_url;
    std::string acquisition_method;
    std::string package_format;
    std::string repository_identity;
    std::string repository_url;
    std::string signing_key_fingerprint;
    std::string signing_key_uid;
    std::string package_version;
    std::string package_revision;
    std::uint64_t package_bytes = 0;
    std::uint64_t repository_metadata_bytes = 0;
    std::uint64_t metadata_network_bytes = 0;
    std::uint64_t total_network_bytes = 0;
    std::uint64_t prior_duration_ms = 0;
    std::string cache_utilization = "none";
    std::string fallback_reason;
    NetworkAccounting network;
    // Online acquisition already created an exclusive private staged file.
    // Offline callers leave this false so the package is first copied into a
    // private exclusive staging artifact before authentication/extraction.
    bool package_is_private_staged = false;
    // Production callers leave these empty to use trusted system tool paths.
    // Deterministic installer tests may supply explicit executables/hooks.
    std::string zstd_executable;
    std::string xz_executable;
    unsigned extraction_timeout_ms = kExtractionTimeoutSeconds * 1000;
    std::function<void(std::string_view)> progress;
    // Deterministic test hooks; production callers leave these empty.
    std::function<void()> test_after_source_open;
    std::function<void()> test_after_authentication;
    std::function<void()> test_before_extraction;
};

struct InstallResult {
    bool ok = false;
    bool skipped = false;
    std::string state = "failed";
    std::string reason;
    std::string detail;
    std::string version_key;
    std::string library_sha256;
    std::string package_sha256;
    std::string source_url;
    std::string acquisition_method;
    std::string package_format;
    std::string package_filename;
    std::string package_version;
    std::string package_revision;
    std::uint64_t package_bytes = 0;
    std::string repository_identity;
    std::string repository_url;
    std::string signing_key_fingerprint;
    std::string signing_key_uid;
    std::uint64_t repository_metadata_bytes = 0;
    std::uint64_t metadata_network_bytes = 0;
    std::uint64_t total_network_bytes = 0;
    std::uint64_t application_payload_bytes = 0;
    std::uint64_t network_header_bytes = 0;
    std::uint64_t network_transport_bytes = 0;
    std::uint64_t transport_overhead_bytes = 0;
    std::uint64_t failed_attempt_bytes = 0;
    std::uint64_t cache_read_bytes = 0;
    std::uint64_t cache_write_bytes = 0;
    bool network_accounting_complete = false;
    bool network_accounting_present = false;
    NetworkAccounting network;
    std::uint64_t installation_duration_ms = 0;
    std::string cache_utilization;
    std::string fallback_reason;
    std::vector<std::string> notices;
    ProviderTelemetry probe;
};

std::string host_architecture();
std::filesystem::path data_home(std::string* error = nullptr);
std::filesystem::path install_root(const std::filesystem::path& data_home_override = {});
std::string detect_driver_version();
std::string detect_driver_stack_name();

// Existing private installation discovery used by the Aurel provider when no
// explicit TST_NVAPI_LIBRARY override is present. Returns an empty path when
// no verified, non-tampered installation matches the current architecture and
// (when provided) driver version.
std::filesystem::path active_private_library(const std::string& expected_driver_version = {},
                                             std::string* reason = nullptr);

Status check_status(const Context& context,
                    const std::filesystem::path& data_directory = {},
                    bool probe_capabilities = true,
                    bool resolve_package = false,
                    const ResolverOptions& options = {});

PackageResolution resolve_standalone_package(
    const Context& context,
    const std::filesystem::path& data_directory = {},
    const ResolverOptions& options = {},
    const std::function<void(std::string_view)>& progress = {});

// Connectivity or proxy failures require operator action before another online
// acquisition; a large archive is unsuitable as a connectivity remedy.
bool network_configuration_failure(std::string_view reason);

std::uint64_t probe_run_package_size(const Context& context, const ResolverOptions& options = {},
                                     std::string* error = nullptr,
                                     NetworkAccounting* accounting = nullptr,
                                     std::string* failure_reason = nullptr);

InstallResult install_online(const Context& context,
                             const std::filesystem::path& data_directory = {},
                             const std::function<void(std::string_view)>& progress = {},
                             const InstallOptions& options = {});

InstallResult install_verified_package(const InstallRequest& request);

bool remove_private_installation(const std::filesystem::path& data_directory, std::string& error);

std::string official_package_url(const std::string& driver_version, const std::string& architecture);
std::string official_checksum_url(const std::string& driver_version, const std::string& architecture);

namespace detail {
inline constexpr const char* kPackageTarget = "libnvidia-api.so.1";
inline constexpr const char* kLicenseTarget = "LICENSE";
inline constexpr const char* kReadmeTarget = "README.txt";
inline constexpr const char* kDebCopyrightTarget = "copyright";

struct InReleaseMetadata {
    struct HashEntry {
        std::string filename;
        std::string sha256;
        std::uint64_t size = 0;
    };
    std::string origin;
    std::string label;
    std::string architecture;
    std::string date_text;
    std::int64_t date_epoch = 0;
    std::string valid_until_text;
    std::int64_t valid_until_epoch = 0;
    bool has_valid_until = false;
    std::vector<HashEntry> sha256_entries;
};

struct PackageMatch {
    std::string package;
    std::string version;
    std::string upstream_version;
    std::string revision;
    std::string architecture;
    std::string filename;
    std::string sha256;
    std::string depends;
    std::uint64_t size = 0;
};

bool validate_relative_member_path(std::string_view name, std::string& error);
bool validate_elf_library(const std::filesystem::path& path, const std::string& architecture,
                          const std::string& driver_version, std::string& error);
bool validate_package_file(const std::filesystem::path& path, std::string& error);
bool parse_package_header(const std::filesystem::path& package, const std::string& driver_version,
                          const std::string& architecture, std::uint64_t& payload_offset,
                          std::string& error);
bool parse_sha256sum(std::string_view text, std::string_view expected_filename,
                     std::string& digest, std::string& error);
bool parse_deb_version(std::string_view version, std::string& upstream_version,
                       std::string& revision, std::string& error);
bool parse_repository_inrelease(std::string_view text, const std::string& expected_architecture,
                                InReleaseMetadata& out, std::string& error);
bool parse_packages_index(std::string_view index, const std::string& package_architecture,
                          const std::string& driver_version, PackageMatch& match,
                          std::string& error, std::string& reason);
bool verify_repository_signature(const std::filesystem::path& gpgv_executable,
                                 const std::filesystem::path& keyring_path,
                                 const std::filesystem::path& inrelease_path,
                                 const std::filesystem::path& verified_output,
                                 const std::vector<std::string>& allowed_fingerprints,
                                 unsigned timeout_ms,
                                 std::string& signing_fingerprint,
                                 std::string& signing_uid,
                                 std::string& error);
bool extract_package_payload(const std::filesystem::path& package, std::uint64_t payload_offset,
                             const std::filesystem::path& destination,
                             const std::string& driver_version, const std::string& architecture,
                             const std::string& zstd_executable, unsigned timeout_ms,
                             std::vector<std::string>& notices, std::string& error);
bool extract_deb_package(const std::filesystem::path& package,
                         const std::filesystem::path& destination,
                         const std::string& driver_version, const std::string& architecture,
                         const std::string& xz_executable, unsigned timeout_ms,
                         std::vector<std::string>& notices, std::string& error);

// Deterministic test entry point for the bounded downloader. Production code
// calls the same fetch path internally; this wrapper exposes accounting to the
// adversarial downloader test helper without changing trust policy.
bool test_fetch_url(const ResolverOptions& options, const FetchRequest& request,
                    FetchResponse& response, std::string& reason, std::string& detail,
                    NetworkAccounting& accounting);
} // namespace detail

} // namespace tst::aurel::installer
