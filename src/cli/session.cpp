// SPDX-License-Identifier: GPL-3.0-or-later
#include "tst/stratum.hpp"
#include "tst/supervisor.hpp"
#include "tst/cuda.hpp"
#include "tst/config.hpp"
#include "tst/cli_contract.hpp"
#include "pool_display.hpp"
#include "console_panels.hpp"
#include "console_style.hpp"
#include "keyboard.hpp"
#include "stats_store.hpp"
#include "guardian.hpp"
#include "monitor_api.hpp"
#include "node_monitor.hpp"
#include "coordinator.hpp"
#include "diagnostics.hpp"
#include "hardware.hpp"
#include "pool_telemetry.hpp"
#include "aurel_installer.hpp"
#include "aurel_installer_context.hpp"
#include "constellation_session.hpp"
#include "tst/constellation_worker.hpp"
#include "tst/device_selection.hpp"
#include "setup_wizard.hpp"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <iomanip>
#include <fstream>
#include <iostream>
#include <mutex>
#include <set>
#include <syncstream>
#include <filesystem>
#include <vector>
#include <thread>

using DeviceDisplay = std::function<void(tst::console::Device)>;

namespace {
volatile std::sig_atomic_t interrupted = 0;
void signal_handler(int) { interrupted = 1; }

bool has_constellation_worker_flag(int argc, char** argv) {
    for (int i = 1; i < argc; ++i)
        if (std::string_view(argv[i]) == "--constellation-worker") return true;
    return false;
}

tst::console::Verbosity parse_verbosity(std::string_view value) {
    if (value == "quiet") return tst::console::Verbosity::quiet;
    if (value == "normal") return tst::console::Verbosity::normal;
    if (value == "verbose") return tst::console::Verbosity::verbose;
    throw std::invalid_argument("invalid verbosity; expected quiet, normal or verbose");
}

std::string verbosity_name(tst::console::Verbosity value) {
    switch (value) {
    case tst::console::Verbosity::quiet: return "quiet";
    case tst::console::Verbosity::normal: return "normal";
    case tst::console::Verbosity::verbose: return "verbose";
    }
    return "normal";
}

bool write_console_state(const std::filesystem::path& path, const tst::console::Options& console,
                         std::string& error) {
    if (path.empty()) { error = "empty console state path"; return false; }
    const auto temporary = path.string() + ".tmp";
    {
        std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
        file << "{\"accepted_notifications\":" << (console.accepted_notifications ? "true" : "false")
             << ",\"job_notifications\":" << (console.job_notifications ? "true" : "false")
             << ",\"compact\":" << (console.compact ? "true" : "false")
             << ",\"verbosity\":\"" << verbosity_name(console.verbosity) << "\""
             << ",\"event_verbosity\":\"" << verbosity_name(console.event_verbosity) << "\"}\n";
        file.close();
        if (!file) { error = "cannot write console state"; return false; }
    }
    std::error_code ignored;
    std::filesystem::remove(path, ignored);
    std::filesystem::rename(temporary, path, ignored);
    if (ignored) { error = "cannot replace console state"; return false; }
    return true;
}

tst::config::Preferences console_preferences(const tst::config::Loaded& loaded,
                                             const tst::console::Options& console) {
    tst::config::Preferences preferences;
    preferences.profile = loaded.profile;
    preferences.output = console.output;
    preferences.color = console.color;
    preferences.unicode = console.unicode;
    preferences.verbosity = verbosity_name(console.verbosity);
    preferences.event_verbosity = verbosity_name(console.event_verbosity);
    preferences.compact = console.compact;
    preferences.accepted_notifications = console.accepted_notifications;
    preferences.job_notifications = console.job_notifications;
    return preferences;
}

struct EarlyCli {
    std::optional<std::string> config_path, profile;
    std::optional<std::string> generate_path, validate_path, diagnostics_export;
    std::optional<std::string> advanced_thermal_package, advanced_thermal_sha256;
    bool list_devices = false, list_profiles = false, force = false;
    bool setup = false, diagnostics = false;
    bool install_advanced_thermal = false, check_advanced_thermal = false;
    bool remove_advanced_thermal = false;
    bool advanced_thermal_run_fallback = false;
    bool save_preferences = false;
};

EarlyCli scan_early(int argc, char** argv) {
    EarlyCli result;
    for (int i = 1; i < argc; ++i) {
        const std::string_view key(argv[i]);
        if (tst::cli::takes_value(key)) {
            if (i + 1 >= argc)
                throw std::invalid_argument("missing value for " + std::string(key));
            const std::string value(argv[++i]);
            if (key == "--config") {
                if (result.config_path) throw std::invalid_argument("duplicate option");
                result.config_path = value;
            } else if (key == "--profile") {
                if (result.profile) throw std::invalid_argument("duplicate option");
                result.profile = value;
            } else if (key == "--generate-config") {
                if (result.generate_path) throw std::invalid_argument("duplicate option");
                result.generate_path = value;
            } else if (key == "--validate-config") {
                if (result.validate_path) throw std::invalid_argument("duplicate option");
                result.validate_path = value;
            } else if (key == "--diagnostics-export") {
                if (result.diagnostics_export) throw std::invalid_argument("duplicate option");
                result.diagnostics_export = value;
            } else if (key == "--advanced-thermal-package") {
                if (result.advanced_thermal_package) throw std::invalid_argument("duplicate option");
                result.advanced_thermal_package = value;
            } else if (key == "--advanced-thermal-sha256") {
                if (result.advanced_thermal_sha256) throw std::invalid_argument("duplicate option");
                result.advanced_thermal_sha256 = value;
            }
            continue;
        }
        if (key == "--list-devices") {
            if (result.list_devices) throw std::invalid_argument("duplicate option");
            result.list_devices = true;
        } else if (key == "--list-profiles") {
            if (result.list_profiles) throw std::invalid_argument("duplicate option");
            result.list_profiles = true;
        } else if (key == "--setup") {
            if (result.setup) throw std::invalid_argument("duplicate option");
            result.setup = true;
        } else if (key == "--diagnostics") {
            if (result.diagnostics) throw std::invalid_argument("duplicate option");
            result.diagnostics = true;
        } else if (key == "--install-advanced-thermal") {
            if (result.install_advanced_thermal) throw std::invalid_argument("duplicate option");
            result.install_advanced_thermal = true;
        } else if (key == "--check-advanced-thermal") {
            if (result.check_advanced_thermal) throw std::invalid_argument("duplicate option");
            result.check_advanced_thermal = true;
        } else if (key == "--remove-advanced-thermal") {
            if (result.remove_advanced_thermal) throw std::invalid_argument("duplicate option");
            result.remove_advanced_thermal = true;
        } else if (key == "--advanced-thermal-run-fallback") {
            if (result.advanced_thermal_run_fallback) throw std::invalid_argument("duplicate option");
            result.advanced_thermal_run_fallback = true;
        } else if (key == "--force") {
            result.force = true;
        } else if (key == "--save-preferences") {
            result.save_preferences = true;
        }
    }
    return result;
}

void require_only_command_options(int argc, char** argv, std::string_view command, bool allow_force) {
    for (int i = 1; i < argc; ++i) {
        const std::string_view key(argv[i]);
        if (key == "--config" || key == "--profile") {
            if (i + 1 >= argc) throw std::invalid_argument("missing value for " + std::string(key));
            ++i;
            continue;
        }
        if (key == command) {
            if (command == "--generate-config" || command == "--validate-config") {
                if (i + 1 >= argc) throw std::invalid_argument("missing value for " + std::string(key));
                ++i;
            }
            continue;
        }
        if (key == "--force" && allow_force) continue;
        throw std::invalid_argument("option " + std::string(key) + " cannot be combined with " + std::string(command));
    }
}

int list_devices() {
#ifdef TST_MINER_CLI
    const auto probe = tst::hardware::probe();
    if (!probe.driver_available || probe.status != tst::hardware::ProbeStatus::ready)
        throw std::runtime_error(probe.detail.empty()
            ? "NVIDIA CUDA driver library is not ready" : probe.detail);
    std::cout << tst::hardware::render_device_list(probe);
    return 0;
#else
    std::cout << "device listing (read-only; no mining, allocation or context retention)\n";
    if (!tst::cuda::native_built()) {
        std::cout << "backend=cuda status=not-built devices=0\n"
                     "backend=cpu-reference status=available devices=1 name=CPU reference engine=cpu_reference\n";
        return 0;
    }
    try {
        auto driver = tst::cuda::native_driver();
        driver->initialize();
        const auto count = driver->device_count();
        for (int index = 0; index < count; ++index) {
            const auto device = driver->device_info(index);
            std::cout << "backend=cuda status=available index=" << device.ordinal
                      << " name=" << device.name
                      << " architecture=sm_" << device.compute_major << device.compute_minor
                      << " pci=" << device.pci_bus_id
                      << " vram_bytes=" << device.total_memory_bytes << "\n";
        }
        if (!count) std::cout << "backend=cuda status=available devices=0\n";
    } catch (const tst::cuda::Error& error) {
        std::cout << "backend=cuda status=" << tst::cuda::describe(error.code())
                  << " devices=0 message=" << error.what() << "\n";
    }
    std::cout << "backend=cpu-reference status=available devices=1 name=CPU reference engine=cpu_reference\n";
    return 0;
#endif
}

void require_diagnostics_options(int argc, char** argv) {
    for (int i = 1; i < argc; ++i) {
        const std::string_view key(argv[i]);
        if (key == "--diagnostics") continue;
        if (key == "--config" || key == "--profile" || key == "--diagnostics-export") {
            if (i + 1 >= argc) throw std::invalid_argument("missing value for " + std::string(key));
            ++i;
            continue;
        }
        throw std::invalid_argument("option " + std::string(key) + " cannot be combined with --diagnostics");
    }
}

void print_advanced_thermal_status(const tst::aurel::installer::Status& status) {
    using namespace tst::aurel::installer;
    std::cout << "Advanced thermal telemetry (Aurel)\n"
              << "  Architecture: " << status.architecture << "\n"
              << "  Driver: " << (status.driver_version.empty() ? "unknown" : status.driver_version) << "\n"
              << "  GPU: " << (status.gpu_name.empty() ? "not detected" : status.gpu_name) << "\n"
              << "  System NVAPI library: "
              << (status.system_library_available ? "available" :
                  "not available (" + (status.system_library_reason.empty() ? "library_missing" : status.system_library_reason) + ")")
              << "\n"
              << "  Private installation: "
              << (status.private_verified ? "verified (" + status.version_key + ")" :
                  status.private_installed ? "invalid (" + (status.private_reason.empty() ? "verification_failed" : status.private_reason) + ")" :
                  "not installed")
              << "\n"
              << "  State: " << status.state;
    if (!status.reason.empty()) std::cout << " (" << status.reason << ")";
    std::cout << "\n";
    if (!status.source_url.empty())
        std::cout << "  Official package: " << status.source_url << "\n";
    if (!status.library_sha256.empty())
        std::cout << "  Library SHA-256: " << status.library_sha256 << "\n";
    if (!status.package_sha256.empty())
        std::cout << "  Package SHA-256: " << status.package_sha256 << "\n";
    if (!status.notices.empty()) {
        std::cout << "  Preserved notices:";
        for (const auto& notice : status.notices) std::cout << " " << notice;
        std::cout << "\n";
    }
    std::cout << "  Probe: " << status.probe_state;
    if (!status.probe_reason.empty()) std::cout << " (" << status.probe_reason << ")";
    std::cout << "\n";
    if (status.probe_state != "disabled") {
        std::cout << "  Hotspot: "
                  << (status.hotspot_supported ? "supported (" + status.hotspot_reason + ")" :
                      "unsupported (" + (status.hotspot_reason.empty() ? status.probe_reason : status.hotspot_reason) + ")")
                  << "\n"
                  << "  Memory junction: "
                  << (status.memory_junction_supported ? "supported (" + status.memory_junction_reason + ")" :
                      "unsupported (" + (status.memory_junction_reason.empty() ? status.probe_reason : status.memory_junction_reason) + ")")
                  << "\n";
    }
    const auto format_bytes = [](std::uint64_t bytes) {
        if (bytes >= 1024ULL * 1024ULL)
            return std::to_string(bytes) + " bytes (" +
                std::to_string((bytes + 1024ULL * 1024ULL / 2ULL) / (1024ULL * 1024ULL)) + " MiB)";
        return std::to_string(bytes) + " bytes (" +
            std::to_string((bytes + 512ULL) / 1024ULL) + " KiB)";
    };
    std::cout << "  Package resolution: " << status.package_status;
    if (!status.package_status_reason.empty()) std::cout << " (" << status.package_status_reason << ")";
    std::cout << "\n";
    if (!status.package_status_detail.empty())
        std::cout << "  Package detail: " << status.package_status_detail << "\n";
    if (!status.acquisition_method.empty())
        std::cout << "  Acquisition: " << status.acquisition_method << "\n";
    if (status.package_bytes > 0)
        std::cout << "  Package size: " << format_bytes(status.package_bytes) << "\n";
    if (!status.package_format.empty())
        std::cout << "  Package format: " << status.package_format;
    if (!status.package_filename.empty()) std::cout << " (" << status.package_filename << ")";
    std::cout << "\n";
    if (!status.package_version.empty())
        std::cout << "  Package version: " << status.package_version << "\n";
    if (!status.repository_identity.empty())
        std::cout << "  Repository: " << status.repository_identity << "\n";
    if (!status.signing_key_fingerprint.empty())
        std::cout << "  Signing key: " << status.signing_key_fingerprint
                  << (status.signing_key_uid.empty() ? "" : " (" + status.signing_key_uid + ")") << "\n";
    if (status.repository_metadata_bytes > 0)
        std::cout << "  Repository metadata: " << status.repository_metadata_bytes << " bytes"
                  << (status.metadata_network_bytes > 0 ? " (network " +
                      std::to_string(status.metadata_network_bytes) + " bytes)" : "") << "\n";
    if (status.total_network_bytes > 0)
        std::cout << "  Total network: " << status.total_network_bytes << " bytes\n";
    if (status.installation_duration_ms > 0)
        std::cout << "  Installation duration: " << status.installation_duration_ms << " ms\n";
    if (!status.cache_utilization.empty())
        std::cout << "  Cache: " << status.cache_utilization << "\n";
    if (!status.fallback_reason.empty())
        std::cout << "  Fallback reason: " << status.fallback_reason << "\n";
    if (status.network_accounting_present) {
        std::cout << "  Installation payload: " << status.application_payload_bytes << " bytes"
                  << "  ·  HTTP headers: " << status.network_header_bytes << " bytes"
                  << "  ·  transport: " << status.network_transport_bytes << " bytes\n"
                  << "  Installation transport overhead: " << status.transport_overhead_bytes << " bytes"
                  << "  ·  failed attempts: " << status.failed_attempt_bytes << " bytes\n"
                  << "  Installation cache I/O: read " << status.cache_read_bytes
                  << " bytes, write " << status.cache_write_bytes << " bytes"
                  << "  ·  accounting " << (status.network_accounting_complete ? "complete" : "incomplete (observed lower bound)") << "\n";
    } else if (!status.cache_utilization.empty() && status.package_status == "installed") {
        std::cout << "  Installation network accounting: not recorded (legacy manifest)\n";
    }
    if (status.network.requests > 0 || status.network.body_bytes > 0 ||
        status.network.cache_read_bytes > 0 || !status.network.complete) {
        std::cout << "  Current invocation network: " << status.network.requests << " request(s)"
                  << "  ·  body " << status.network.body_bytes << " bytes"
                  << "  ·  headers " << status.network.header_bytes << " bytes"
                  << "  ·  transport " << status.network.transport_bytes() << " bytes"
                  << "  ·  " << (status.network.complete ? "complete" : "incomplete (observed lower bound)") << "\n";
    }
    std::cout << "  Read-only; authoritative qualified memory junction telemetry may arm automatic Guardian VRAM protection.\n";
}

int run_advanced_thermal_command(const EarlyCli& early, int argc, char** argv) {
    using namespace tst::aurel::installer;
    const bool install = early.install_advanced_thermal;
    const bool check = early.check_advanced_thermal;
    const bool remove = early.remove_advanced_thermal;
    if (early.advanced_thermal_package || early.advanced_thermal_sha256) {
        if (!install)
            throw std::invalid_argument("--advanced-thermal-package and --advanced-thermal-sha256 require --install-advanced-thermal");
        if (!early.advanced_thermal_package || !early.advanced_thermal_sha256)
            throw std::invalid_argument("offline installation requires both --advanced-thermal-package PATH and --advanced-thermal-sha256 HEX");
    }
    if (early.advanced_thermal_run_fallback && !install)
        throw std::invalid_argument("--advanced-thermal-run-fallback requires --install-advanced-thermal");
    if (early.advanced_thermal_run_fallback && early.advanced_thermal_package)
        throw std::invalid_argument("--advanced-thermal-run-fallback cannot be combined with an offline package");
    const auto allowed = [&](int i) {
        const std::string_view key(argv[i]);
        if (key == "--install-advanced-thermal" || key == "--check-advanced-thermal" ||
            key == "--remove-advanced-thermal") return true;
        if (key == "--advanced-thermal-run-fallback") return true;
        if (install && (key == "--advanced-thermal-package" || key == "--advanced-thermal-sha256"))
            return i + 1 < argc;
        return false;
    };
    for (int i = 1; i < argc; ++i) {
        const std::string_view key(argv[i]);
        if (key == "--advanced-thermal-package" || key == "--advanced-thermal-sha256") {
            if (!install) throw std::invalid_argument("option " + std::string(key) + " requires --install-advanced-thermal");
            ++i;
            continue;
        }
        if (!allowed(i))
            throw std::invalid_argument("option " + std::string(key) + " cannot be combined with advanced thermal command");
    }
    if (check) {
        const auto context = detect_system_context();
        const auto status = check_status(context, {}, true, true);
        print_advanced_thermal_status(status);
        return 0;
    }
    if (remove) {
        std::string error;
        if (!remove_private_installation({}, error))
            throw std::runtime_error("cannot remove private advanced thermal installation: " + error);
        std::cout << "Private advanced thermal installation removed (or was not present).\n"
                     "No system library, driver or kernel module was changed.\n";
        return 0;
    }
    const auto context = detect_system_context();
    InstallResult result;
    if (early.advanced_thermal_package) {
        InstallRequest request;
        request.package_path = *early.advanced_thermal_package;
        request.expected_sha256 = *early.advanced_thermal_sha256;
        request.driver_version = context.driver_version;
        request.driver_stack = context.driver_stack;
        request.architecture = context.architecture.empty() ? host_architecture() : context.architecture;
        request.pci = context.pci;
        request.progress = [](std::string_view step) {
            std::cout << "advanced-thermal: " << step << "\n";
        };
        result = install_verified_package(request);
        if (result.package_format == "run") {
            result.source_url = official_package_url(request.driver_version, request.architecture);
        }
    } else {
        InstallOptions options;
        options.allow_run_fallback = early.advanced_thermal_run_fallback;
        result = install_online(context, {}, [](std::string_view step) {
            std::cout << "advanced-thermal: " << step << "\n";
        }, options);
    }
    if (result.ok) {
        std::cout << "Advanced thermal installation: " << result.state;
        if (result.skipped) std::cout << " (skipped)";
        if (!result.reason.empty()) std::cout << " (" << result.reason << ")";
        std::cout << "\n";
    } else {
        std::cerr << "tst-swap-miner: advanced thermal installation failed: " << result.state;
        if (!result.reason.empty()) std::cerr << " (" << result.reason << ")";
        std::cerr << "\n";
    }
    if (!result.detail.empty()) std::cout << "  Detail: " << result.detail << "\n";
    if (!result.ok && network_configuration_failure(result.reason)) {
        std::cout << "  Offline option: obtain an exact official NVIDIA package and its authenticated SHA-256.\n"
                     "  ./tst-swap-miner --install-advanced-thermal --advanced-thermal-package PATH --advanced-thermal-sha256 HEX\n";
    }
    if (!result.version_key.empty()) std::cout << "  Version: " << result.version_key << "\n";
    if (!result.library_sha256.empty()) std::cout << "  Library SHA-256: " << result.library_sha256 << "\n";
    if (!result.package_sha256.empty()) std::cout << "  Package SHA-256: " << result.package_sha256 << "\n";
    if (!result.source_url.empty()) std::cout << "  Official source: " << result.source_url << "\n";
    if (!result.acquisition_method.empty())
        std::cout << "  Acquisition: " << result.acquisition_method << "\n";
    if (!result.package_format.empty())
        std::cout << "  Package format: " << result.package_format
                  << (result.package_filename.empty() ? "" : " (" + result.package_filename + ")") << "\n";
    if (result.package_bytes > 0)
        std::cout << "  Package size: " << result.package_bytes << " bytes\n";
    if (!result.repository_identity.empty())
        std::cout << "  Repository: " << result.repository_identity << "\n";
    if (!result.signing_key_fingerprint.empty())
        std::cout << "  Signing key: " << result.signing_key_fingerprint
                  << (result.signing_key_uid.empty() ? "" : " (" + result.signing_key_uid + ")") << "\n";
    if (result.repository_metadata_bytes > 0)
        std::cout << "  Repository metadata: " << result.repository_metadata_bytes << " bytes"
                  << (result.metadata_network_bytes > 0 ? " (network " +
                      std::to_string(result.metadata_network_bytes) + " bytes)" : "") << "\n";
    if (result.total_network_bytes > 0)
        std::cout << "  Total network: " << result.total_network_bytes << " bytes\n";
    if (result.installation_duration_ms > 0)
        std::cout << "  Installation duration: " << result.installation_duration_ms << " ms\n";
    if (!result.cache_utilization.empty())
        std::cout << "  Cache: " << result.cache_utilization << "\n";
    if (!result.fallback_reason.empty())
        std::cout << "  Fallback reason: " << result.fallback_reason << "\n";
    if (result.network_accounting_present) {
        std::cout << "  Installation payload: " << result.application_payload_bytes << " bytes"
                  << "  ·  HTTP headers: " << result.network_header_bytes << " bytes"
                  << "  ·  transport: " << result.network_transport_bytes << " bytes\n"
                  << "  Installation transport overhead: " << result.transport_overhead_bytes << " bytes"
                  << "  ·  failed attempts: " << result.failed_attempt_bytes << " bytes\n"
                  << "  Installation cache I/O: read " << result.cache_read_bytes
                  << " bytes, write " << result.cache_write_bytes << " bytes"
                  << "  ·  accounting " << (result.network_accounting_complete ? "complete" : "incomplete (observed lower bound)") << "\n";
    }
    if (result.network.requests > 0 || result.network.body_bytes > 0 ||
        result.network.cache_read_bytes > 0 || !result.network.complete) {
        std::cout << "  Current invocation network: " << result.network.requests << " request(s)"
                  << "  ·  body " << result.network.body_bytes << " bytes"
                  << "  ·  headers " << result.network.header_bytes << " bytes"
                  << "  ·  transport " << result.network.transport_bytes() << " bytes"
                  << "  ·  " << (result.network.complete ? "complete" : "incomplete (observed lower bound)") << "\n";
    }
    if (!result.notices.empty()) {
        std::cout << "  Preserved notices:";
        for (const auto& notice : result.notices) std::cout << " " << notice;
        std::cout << "\n";
    }
    if (result.ok) {
        std::cout << "  Probe: " << result.probe.state;
        if (!result.probe.reason.empty()) std::cout << " (" << result.probe.reason << ")";
        std::cout << "\n";
        if (result.probe.state != "disabled") {
            std::cout << "  Hotspot: " << (result.probe.hotspot.valid ? "supported" : "unsupported")
                      << " (" << (result.probe.hotspot.valid ? result.probe.hotspot.qualification :
                                  (result.probe.hotspot.reason.empty() ? result.probe.reason : result.probe.hotspot.reason)) << ")\n";
            std::cout << "  Memory junction: " << (result.probe.memory_junction.valid ? "supported" : "unsupported")
                      << " (" << (result.probe.memory_junction.valid ? result.probe.memory_junction.qualification :
                                  (result.probe.memory_junction.reason.empty() ? result.probe.reason : result.probe.memory_junction.reason)) << ")\n";
        }
        std::cout << "  Enable advanced telemetry with --advanced-thermal or observatory.advanced_thermal=true.\n"
                     "  Standard NVML telemetry, Guardian and mining continue if this optional library is absent.\n";
        return 0;
    }
    return 1;
}

int run_config_command(const EarlyCli& early, int argc, char** argv) {
    if ((early.advanced_thermal_package || early.advanced_thermal_sha256) &&
        !early.install_advanced_thermal)
        throw std::invalid_argument("--advanced-thermal-package and --advanced-thermal-sha256 require --install-advanced-thermal");
    if (early.advanced_thermal_run_fallback && !early.install_advanced_thermal)
        throw std::invalid_argument("--advanced-thermal-run-fallback requires --install-advanced-thermal");
    int actions = int(early.generate_path.has_value()) + int(early.validate_path.has_value()) +
        int(early.list_devices) + int(early.list_profiles) + int(early.setup) + int(early.diagnostics) +
        int(early.install_advanced_thermal) + int(early.check_advanced_thermal) +
        int(early.remove_advanced_thermal);
    if (actions == 0) return -1;
    if (actions > 1) throw std::invalid_argument("configuration commands cannot be combined");
    if (early.install_advanced_thermal || early.check_advanced_thermal || early.remove_advanced_thermal)
        return run_advanced_thermal_command(early, argc, argv);
    if (early.setup) {
        require_only_command_options(argc, argv, "--setup", false);
        return tst::wizard::run_setup(early.config_path.value_or(""),
                                      early.profile.value_or(""));
    }
    if (early.diagnostics) {
        require_diagnostics_options(argc, argv);
        return tst::diagnostics::run_diagnostics(
            early.config_path.value_or(""), early.profile.value_or(""),
            early.diagnostics_export.value_or(""));
    }
    if (early.generate_path) {
        require_only_command_options(argc, argv, "--generate-config", true);
        std::string error;
        const auto profile = early.profile.value_or("default");
        if (!tst::config::write_template(*early.generate_path, profile, early.force, error))
            throw std::invalid_argument(error);
        std::cout << "configuration template written: " << *early.generate_path
                  << " (default_profile=" << profile << ")\n";
        return 0;
    }
    if (early.validate_path) {
        require_only_command_options(argc, argv, "--validate-config", false);
        if (early.config_path)
            throw std::invalid_argument("--validate-config and --config cannot be combined; validate one path");
        auto settings = tst::config::load_file(*early.validate_path, early.profile.value_or(""));
        std::cout << "configuration valid: " << *early.validate_path
                  << " (profile " << settings.profile << ")\n"
                  << tst::config::redacted_summary(settings);
        return 0;
    }
    if (early.list_profiles) {
        require_only_command_options(argc, argv, "--list-profiles", false);
        const auto names = tst::config::profile_names(early.config_path.value_or(""));
        std::cout << "profiles:\n";
        for (const auto& name : names) std::cout << "  " << name << "\n";
        return 0;
    }
    if (early.list_devices) {
        require_only_command_options(argc, argv, "--list-devices", false);
        if (early.config_path || early.profile)
            throw std::invalid_argument("--list-devices does not load a mining configuration");
        return list_devices();
    }
    return -1;
}

class ObservatoryChannel {
public:
    explicit ObservatoryChannel(std::filesystem::path directory) : directory_(std::move(directory)) {
        if (!std::filesystem::create_directory(directory_))
            throw std::runtime_error("Observatory worker directory already exists");
#ifndef _WIN32
        std::error_code error;
        std::filesystem::permissions(directory_, std::filesystem::perms::owner_all, error);
        if (error) {
            std::filesystem::remove(directory_, error);
            throw std::runtime_error("cannot restrict Observatory worker directory");
        }
#endif
    }
    ~ObservatoryChannel() {
        std::error_code ignored;
        std::filesystem::remove(path(), ignored);
        std::filesystem::remove(directory_ / "worker.json.tmp", ignored);
        std::filesystem::remove(directory_, ignored);
    }
    std::filesystem::path path() const { return directory_ / "worker.json"; }
private:
    std::filesystem::path directory_;
};
// Actionable next step for a startup or session failure; heuristic on the cause text only.
std::string failure_recommendation(std::string_view cause) {
    const auto has = [&](std::string_view needle) { return cause.find(needle) != std::string_view::npos; };
    if (has("driver") || has("CUDA") || has("cuda") || has("GPU") || has("device"))
        return "Check the official NVIDIA driver and GPU visibility, then run ./tst-swap-miner --diagnostics.";
    if (has("pool") || has("authentication") || has("connect") || has("login"))
        return "Check the pool address, credentials and network, then re-run ./tst-swap-miner --setup to test connectivity.";
    if (has("config") || has("profile") || has("option") || has("Guardian") || has("guardian"))
        return "Fix the configuration (./tst-swap-miner --validate-config PATH) or re-run ./tst-swap-miner --setup.";
    return "Run ./tst-swap-miner --diagnostics for a local health check, then retry.";
}

std::string cuda_error_message(const tst::cuda::Error& error) {
    const auto message = std::string(error.what());
    if (error.native_code() == 222 || error.code() == tst::cuda::ErrorCode::kernels_unavailable)
        return "CUDA kernels unavailable (missing compatible native cubin or PTX JIT unsupported): " +
            message;
    return message;
}
int device_exit(const tst::cuda::Error& error) {
    using enum tst::cuda::ErrorCode;
    switch (error.code()) {
    case no_device:
    case invalid_device:
    case not_built:
    case kernels_unavailable: return 5;
    case memory_limit: return 6;
    default: return 4;
    }
}
std::string platform_name() {
#ifdef _WIN32
    return "windows";
#else
    return "linux";
#endif
}
std::string miner_metadata_json(const tst::config::Settings& settings, std::string_view engine_id,
                                bool supervised, bool history_enabled) {
    std::string out = "{\"profile\":\"" + settings.profile +
        "\",\"engine\":\"" + std::string(engine_id) +
        "\",\"memory_layout\":\"" + settings.device.memory_layout +
        "\",\"mode\":\"" + (supervised ? "supervised" : "direct") +
        "\",\"history_enabled\":" + (history_enabled ? "true" : "false") + "}";
    return out;
}
tst::coordinator::Info coordinator_info(const tst::config::Settings& settings,
                                        std::string_view engine_id, bool guardian_enabled,
                                        bool watchdog_enabled, bool node_enabled,
                                        bool history_enabled) {
    tst::coordinator::Info info;
    info.host_id = settings.coordinator.host_id.value_or("");
    info.platform = platform_name();
    info.role = settings.coordinator.role;
    info.engine_id = std::string(engine_id);
    info.engine_name = std::string(engine_id);
    info.engine_status = "unknown";
    for (const auto& engine : tst::config::known_engines()) {
        if (engine.id == info.engine_id) {
            info.engine_name = engine.name;
            info.engine_status = engine.status;
            break;
        }
    }
    info.profile = settings.profile;
    info.memory_layout = settings.device.memory_layout;
    info.guardian_enabled = guardian_enabled;
    info.watchdog_enabled = watchdog_enabled;
    info.node_enabled = node_enabled;
    info.history_enabled = history_enabled;
    return info;
}
}
#ifdef TST_SESSION_SHIP
#if X10_MEM8
tst::stratum::PoolPipeline ship_pool_pipeline(unsigned cpu_workers, std::string_view mem_mode, DeviceDisplay, bool human);
#else
tst::stratum::PoolPipeline ship_pool_pipeline(unsigned cpu_workers, DeviceDisplay, bool human);
#endif
int tst_selftest_main(int argc, char** argv);

namespace {
int run_constellation_worker_cli(int argc, char** argv) {
    auto factory = [](unsigned cpu_workers, std::string_view mem_mode, bool human) {
#if X10_MEM8
        return ship_pool_pipeline(cpu_workers, mem_mode, [](tst::console::Device) {}, human);
#else
        if (mem_mode == "8g")
            throw std::runtime_error("compact 8G worker layout requires the 8G package");
        (void)mem_mode;
        return ship_pool_pipeline(cpu_workers, [](tst::console::Device) {}, human);
#endif
    };
    auto verify = [](std::string_view uuid, std::string_view pci, std::string& error) {
        return tst::hardware::verify_worker_device_identity(uuid, pci, error);
    };
    return tst::constellation::run_solver_worker(argc, argv, std::move(factory), verify);
}
int run_selftest(int argc, char** argv) {
    std::vector<char*> arguments{argv[0], argv[1]};
    bool have_coin = false;
    for (int i = 2; i < argc; ++i) {
        const std::string_view option(argv[i]);
        if (option == "--coin") {
            if (have_coin || i + 1 == argc) throw std::invalid_argument("specify --coin once with a value");
            have_coin = true;
            if (!tst::find_coin(std::string_view(argv[++i]))) throw std::invalid_argument("unknown coin");
            continue;
        }
        arguments.push_back(argv[i]);
#if X10_MEM8
        if (option == "--mem-mode" && i + 1 < argc) arguments.push_back(argv[++i]);
#endif
    }
    arguments.push_back(nullptr);
    return tst_selftest_main(static_cast<int>(arguments.size() - 1), arguments.data());
}
} // namespace
int tst_pool_main(int argc, char** argv) {
    tst::console::style::enable_console_utf8();
    if (has_constellation_worker_flag(argc, argv))
        return run_constellation_worker_cli(argc, argv);
#else
namespace {
tst::stratum::PoolPipeline make_constellation_cuda_pipeline(unsigned, std::string_view, bool) {
#if defined(TST_SESSION_CUDA)
    return [](const tst::stratum::PoolHooks& hooks, std::optional<unsigned> limit,
              std::stop_token stop) {
        tst::cuda::CudaSolver solver;
        std::uint64_t processed = 0;
        const tst::solver::Limits limits{8589934592ULL, 300000000000ULL, 64};
        while (!stop.stop_requested()) {
            tst::solver::Job job;
            try {
                job = hooks.next();
            } catch (...) {
                break;
            }
            if (!hooks.is_current(job)) continue;
            auto result = solver.solve(job, limits, stop);
            if (stop.stop_requested()) break;
            if (result.status != tst::solver::Status::complete) {
                if (hooks.drop) hooks.drop(job, result);
                throw tst::stratum::SolverFault("CudaSolver graph incomplete");
            }
            if (!hooks.is_current(job)) {
                if (hooks.drop) hooks.drop(job, result);
                continue;
            }
            if (hooks.publish) hooks.publish(job, result);
            if (limit && ++processed >= *limit) break;
        }
    };
#else
    return {};
#endif
}
int run_constellation_worker_cli(int argc, char** argv) {
    if (!tst::cuda::native_built()) return 2;
    auto factory = [](unsigned, std::string_view mem_mode, bool) {
        if (mem_mode == "8g")
            throw std::runtime_error("compact 8G worker layout requires the 8G package");
        return make_constellation_cuda_pipeline(0, {}, true);
    };
    auto verify = [](std::string_view uuid, std::string_view pci, std::string& error) {
        return tst::hardware::verify_worker_device_identity(uuid, pci, error);
    };
    return tst::constellation::run_solver_worker(argc, argv, std::move(factory), verify);
}
}
int main(int argc, char** argv) {
    tst::console::style::enable_console_utf8();
    if (has_constellation_worker_flag(argc, argv))
        return run_constellation_worker_cli(argc, argv);
#endif
    using namespace tst::stratum;
    tst::console::Options console;
    std::unique_ptr<tst::console::Display> display;
    std::atomic<bool> keyboard_quit{false};
    bool guardian_requested_for_exit = false;
    try {
#ifdef TST_SESSION_SHIP
        if (argc >= 2 && std::string_view(argv[1]) == "--selftest") return run_selftest(argc, argv);
#endif
        if (argc == 1 || (argc == 2 && std::string_view(argv[1]) == "--help")) {
            std::cout << "OFFLINE localhost Swap protocol simulation client\n"
                "tst-session --run --port N [--duration-ms N] [--max-reconnects N] [--shares N] [--max-graphs N]\n"
                "            [--response-timeout-ms N] [--connect-timeout-ms N] [--login NAME]\n"
                "Reporting: --output auto|human|json, --color auto|always|never,\n"
                "           --verbosity quiet|normal|verbose, --event-verbosity quiet|normal|verbose,\n"
                "           --console compact|detailed, --unicode auto|always|never,\n"
                "           --accepted-notifications on|off, --job-notifications on|off,\n"
                "           --report-interval-ms N (default 10000), --summary-interval-ms N.\n"
                "Console keys: H G E S N T ? panels; A accepted shares; J new jobs;\n"
                "              V verbosity; C compact/detailed; P/R pause/resume; Q quit.\n"
                "Accepted-share and new-job lines are off by default; rejected, stale,\n"
                "connection, Guardian and fault events remain visible.\n"
                "Configuration: --config PATH, --profile NAME, --generate-config PATH [--force],\n"
                "               --validate-config PATH, --list-profiles, --list-devices,\n"
                "               --save-preferences, --persist-stats [--stats-path PATH],\n"
                "               --setup (interactive wizard), --diagnostics [--diagnostics-export PATH].\n"
                "Observatory: [--monitor-port PORT] [--telemetry-json] [--advanced-thermal]\n"
                "Guardian: --guardian-dir PATH [--guardian-pci DOMAIN:BUS:DEVICE.FUNCTION]\n"
                "          [--guardian-core-c N] [--guardian-hotspot-c N] [--guardian-memory-c N]\n"
                "          [--guardian-memory-junction-c N] [--guardian-hysteresis-c N] [--guardian-min-gps N]\n"
                "Coin selection: --coin xwp (default).\n"
                "Offline defaults: 2000ms duration, 2 reconnects, 1 submission result, 500ms response timeout.\n"
                "tst-session --run --pool HOST:PORT [--pool HOST:PORT ...] --login NAME [--pass WORKER]\n"
                "            [--duration-ms N] [--shares N] [--max-graphs N] [--profile-pool]\n"
                "            [--pool-failover N (default 3)]\n"
                "Pool mining runs until stopped unless a session limit is set.\n"
                "            [--cpu-workers 1|2|3 (default 3)] [--workers N (deprecated alias)]\n"
                "            [--watchdog-timeout-ms N (default 30000; 0 disables stall check)]\n"
                "            [--watchdog-max-restarts N (default 5)] [--no-watchdog]\n"
#if X10_MEM8
                "tst-session --selftest [--json] [--mem-mode auto|12g|8g]\n"
#else
                "tst-session --selftest [--json]\n"
#endif
                "Selftest verifies the three mainnet fixtures and runs a short GPU solve. No network.\n"
                "Pool mode uses Swap " << tst::default_coin.algo.variant
                << " over plain TCP and requires a CUDA build. SIGINT and SIGTERM cancel.\n";
            return 0;
        }
        const auto early = scan_early(argc, argv);
        if (const auto result = run_config_command(early, argc, argv); result >= 0) return result;
        auto loaded = tst::config::load(
            early.config_path.value_or(""), early.profile.value_or(""));
        const auto& settings = loaded.settings;
        RunConfig config;
        const auto* coin = tst::find_coin(std::string_view(settings.session.coin));
        if (!coin) throw std::invalid_argument("unknown coin in configuration");
        bool run = false, workers_given = false, worker = false, no_watchdog = !settings.watchdog.enabled;
        bool password_given = !settings.pool.password.empty();
        bool login_given = !settings.pool.login.empty();
        bool save_preferences = early.save_preferences;
        for (const auto& endpoint_text : settings.pool.endpoints) {
            const auto endpoint = parse_pool_endpoint(endpoint_text);
            config.pools.push_back(endpoint);
            if (config.pools.size() == 1) {
                config.pool_host = endpoint.host;
                config.port = endpoint.port;
            }
        }
        config.failover_after = settings.pool.failover_after;
        if (!settings.pool.login.empty()) config.protocol.credentials.login = settings.pool.login;
        if (!settings.pool.password.empty()) config.protocol.credentials.password = settings.pool.password;
        config.protocol.credentials.agent = settings.pool.agent;
        config.cpu_workers = settings.worker.cpu_workers;
        config.duration_ms = settings.session.duration_ms;
        config.max_graphs = settings.session.max_graphs;
        config.max_submissions = settings.session.shares;
        config.max_reconnects = settings.session.max_reconnects;
        if (loaded.used_config) {
            config.protocol.response_timeout_ms = settings.session.response_timeout_ms;
            config.connect_timeout_ms = settings.session.connect_timeout_ms;
        }
        console.output = settings.console.output;
        console.color = settings.console.color;
        console.unicode = settings.console.unicode;
        console.compact = settings.console.compact;
        console.accepted_notifications = settings.console.accepted_notifications;
        console.job_notifications = settings.console.job_notifications;
        console.verbosity = parse_verbosity(settings.console.verbosity);
        console.event_verbosity = parse_verbosity(settings.logging.event_verbosity);
        console.summary_interval_ms = settings.console.summary_interval_ms;
        config.report_interval_ms = settings.console.report_interval_ms;
        const bool config_max_graphs = settings.session.max_graphs.has_value();
        const bool config_shares = settings.session.shares.has_value();
        const bool configured_timeouts = loaded.used_config;
        std::string heartbeat_path, guardian_checkpoint;
        std::filesystem::path observatory_state, console_state;
        unsigned monitor_port = settings.observatory.monitor_port.value_or(0);
        // Worker-only: the supervisor binds the Observatory API and tells the worker its
        // port so the startup banner reports the authoritative runtime state.
        unsigned observatory_api_port = 0;
        bool telemetry_json = settings.observatory.telemetry_json;
        bool advanced_thermal = settings.observatory.advanced_thermal;
        bool persistent_stats = settings.statistics.persist;
        std::string stats_path = settings.statistics.path.value_or("");
        if (persistent_stats && stats_path.empty())
            stats_path = tst::config::default_statistics_path().string();
        if (persistent_stats && stats_path.empty())
            throw std::invalid_argument("persistent statistics require a usable state directory or stats.path");
        tst::guardian::Options guardian_options;
        guardian_options.directory = settings.guardian.directory;
        if (!settings.guardian.pci.empty())
            guardian_options.pci = tst::guardian::canonical_pci(settings.guardian.pci);
        guardian_options.limits = {settings.guardian.core_c, settings.guardian.hotspot_c,
                                   settings.guardian.memory_c};
        guardian_options.memory_junction_c = settings.guardian.memory_junction_c;
        guardian_options.hysteresis = settings.guardian.hysteresis;
        guardian_options.minimum_gps = settings.guardian.minimum_gps;
        bool guardian_requested = settings.guardian_requested();
        std::string engine_id = settings.engine.id == "auto" ? "sch1" : settings.engine.id;
        std::string memory_layout = settings.device.memory_layout;
        std::string mem_mode = settings.device.memory_layout;
        unsigned watchdog_timeout_ms = settings.watchdog.timeout_ms;
        unsigned watchdog_max_restarts = settings.watchdog.max_restarts;
        std::vector<std::string_view> seen;
        for (int i=1; i<argc; ++i) {
            const std::string_view key(argv[i]);
            if (key != "--pool" && std::find(seen.begin(),seen.end(),key) != seen.end())
                throw std::invalid_argument("duplicate option");
            seen.push_back(key);
            if (key == "--run") { run = true; continue; }
            if (key == "--telemetry-json") { telemetry_json = true; continue; }
            if (key == "--advanced-thermal") { advanced_thermal = true; continue; }
            if (key == "--persist-stats") { persistent_stats = true; if (stats_path.empty()) stats_path = tst::config::default_statistics_path().string(); continue; }
            if (key == "--save-preferences") { save_preferences = true; continue; }
            if (key == "--profile-pool") { config.protocol.profile = true; continue; }
            if (key == "--worker") { worker = true; continue; }
            if (key == "--no-watchdog") { no_watchdog = true; continue; }
            if (key == "--mem-mode") {
                if (i+1 == argc) throw std::invalid_argument("missing value");
                mem_mode = argv[++i];
                if (mem_mode != "auto" && mem_mode != "12g" && mem_mode != "8g")
                    throw std::invalid_argument("--mem-mode must be auto, 12g or 8g");
                continue;
            }
            if (i+1 == argc) throw std::invalid_argument("missing value");
            if (key == "--config" || key == "--profile") { ++i; continue; }
            if (key == "--output" || key == "--color" || key == "--verbosity" ||
                key == "--event-verbosity" || key == "--unicode" || key == "--console" ||
                key == "--accepted-notifications" || key == "--job-notifications") {
                const std::string_view value(argv[++i]);
                if (key == "--output" && (value == "auto" || value == "human" || value == "json"))
                    console.output = value;
                else if (key == "--color" && (value == "auto" || value == "always" || value == "never"))
                    console.color = value;
                else if (key == "--verbosity") {
                    console.verbosity = parse_verbosity(value);
                    console.event_verbosity = console.verbosity;
                }
                else if (key == "--event-verbosity") console.event_verbosity = parse_verbosity(value);
                else if (key == "--unicode" && (value == "auto" || value == "always" || value == "never"))
                    console.unicode = value;
                else if (key == "--console" && (value == "compact" || value == "detailed"))
                    console.compact = value == "compact";
                else if (key == "--accepted-notifications" && (value == "on" || value == "off"))
                    console.accepted_notifications = value == "on";
                else if (key == "--job-notifications" && (value == "on" || value == "off"))
                    console.job_notifications = value == "on";
                else throw std::invalid_argument("invalid reporting option");
                continue;
            }
            if (key == "--coin") {
                coin = tst::find_coin(std::string_view(argv[++i]));
                if (!coin) throw std::invalid_argument("unknown coin");
                continue;
            }
            if (key == "--stats-path") {
                stats_path = argv[++i];
                if (stats_path.empty()) throw std::invalid_argument("--stats-path requires a non-empty path");
                persistent_stats = true;
                continue;
            }
            if (key == "--observatory-state") { observatory_state = argv[++i]; continue; }
            if (key == "--console-state") { console_state = argv[++i]; continue; }
            if (key == "--guardian-dir") { guardian_options.directory = argv[++i]; guardian_requested = true; continue; }
            if (key == "--guardian-pci") { guardian_options.pci = tst::guardian::canonical_pci(argv[++i]); guardian_requested = true; continue; }
            if (key == "--guardian-checkpoint") { guardian_checkpoint = argv[++i]; continue; }
            if (key == "--watchdog-heartbeat") { heartbeat_path = argv[++i]; continue; }
            if (key == "--watchdog-timeout-ms") {
                watchdog_timeout_ms = tst::c29s::parse_u32(argv[++i]);
                if (watchdog_timeout_ms > 600000) throw std::invalid_argument("watchdog timeout overflow");
                continue;
            }
            if (key == "--watchdog-max-restarts") {
                watchdog_max_restarts = tst::c29s::parse_u32(argv[++i]);
                if (watchdog_max_restarts > 20) throw std::invalid_argument("watchdog restart limit overflow");
                continue;
            }
            if (key == "--pool") {
                const auto endpoint = parse_pool_endpoint(argv[++i]);
                config.pools.push_back(endpoint);
                if (config.pools.size() == 1) {
                    config.pool_host = endpoint.host;
                    config.port = endpoint.port;
                }
                continue;
            }
            if (key == "--pool-failover") {
                config.failover_after = parse_failover_after(argv[++i]);
                continue;
            }
            if (key == "--login") { config.protocol.credentials.login = argv[++i]; login_given = true; continue; }
            if (key == "--pass") { config.protocol.credentials.password = argv[++i]; password_given = true; continue; }
            if (key == "--cpu-workers" || key == "--workers") {
                if (workers_given) throw std::invalid_argument("duplicate cpu worker option");
                workers_given = true;
                config.cpu_workers = parse_cpu_workers(argv[++i]);
                continue;
            }
            const auto value = tst::c29s::parse_u32(argv[++i]);
            if (key == "--port") { if (value > 65535) throw std::invalid_argument("port overflow"); config.port = static_cast<std::uint16_t>(value); }
            else if (key == "--duration-ms") config.duration_ms = value;
            else if (key == "--max-reconnects") config.max_reconnects = value;
            else if (key == "--shares") config.max_submissions = value;
            else if (key == "--max-graphs") config.max_graphs = value;
            else if (key == "--summary-interval-ms") {
                if (value < 1000 || value > 3600000) throw std::invalid_argument("summary interval must be 1000–3600000 ms");
                console.summary_interval_ms = value;
            }
            else if (key == "--observatory-api-port") {
                if (value < 1024 || value > 65535) throw std::invalid_argument("observatory API port must be 1024–65535");
                observatory_api_port = value;
            }
            else if (key == "--monitor-port") {
                if (value < 1024 || value > 65535) throw std::invalid_argument("monitor port must be 1024–65535");
                monitor_port = value;
            }
            else if (key == "--guardian-core-c") { guardian_options.limits[0] = value; guardian_requested = true; }
            else if (key == "--guardian-hotspot-c") { guardian_options.limits[1] = value; guardian_requested = true; }
            else if (key == "--guardian-memory-c") { guardian_options.limits[2] = value; guardian_requested = true; }
            else if (key == "--guardian-memory-junction-c") { guardian_options.memory_junction_c = value; guardian_requested = true; }
            else if (key == "--guardian-hysteresis-c") { guardian_options.hysteresis = value; guardian_requested = true; }
            else if (key == "--guardian-min-gps") { guardian_options.minimum_gps = value; guardian_requested = true; }
            else if (key == "--guardian-nonce-first") config.nonce_first = value;
            else if (key == "--guardian-nonce-stride") config.nonce_stride = value;
            else if (key == "--report-interval-ms") config.report_interval_ms = value;
            else if (key == "--response-timeout-ms") config.protocol.response_timeout_ms = value;
            else if (key == "--connect-timeout-ms") config.connect_timeout_ms = value;
            else throw std::invalid_argument("unknown option");
        }
#if !X10_MEM8
        if (mem_mode == "8g")
            throw std::invalid_argument("configured memory layout '8g' requires the 8G pool package; this build supports auto or the 12G layout");
#endif
        memory_layout = mem_mode;
        loaded.settings.console.compact = console.compact;
        if (loaded.settings.device.memory_layout != mem_mode)
            loaded.settings.device.memory_layout = mem_mode;
        config.protocol.coin = coin->id;
        if (!run) throw std::invalid_argument("explicit --run required");
        auto has = [&](std::string_view key) { return std::find(seen.begin(), seen.end(), key) != seen.end(); };
        const bool live = !config.pools.empty();
        if (!live && !config.max_reconnects.has_value()) config.max_reconnects = 2;
        if (has("--observatory-state") && (!worker || heartbeat_path.empty() || observatory_state.empty()))
            throw std::invalid_argument("Observatory state path requires a supervised worker");
        if (has("--observatory-api-port") && !worker)
            throw std::invalid_argument("--observatory-api-port is an internal worker option");
        if (worker && monitor_port) {
            if (has("--monitor-port"))
                throw std::invalid_argument("only the supervisor may bind the Observatory API");
            monitor_port = 0;
        }
        if (guardian_requested) {
            guardian_requested_for_exit = true;
            const bool constellation_guardian = tst::deviceselect::constellation_requested(settings);
            if (constellation_guardian) {
                if (guardian_options.directory.empty())
                    throw std::invalid_argument("Guardian requires a directory for multi-device supervision");
                tst::guardian::Options probe_options = guardian_options;
                probe_options.pci = "0000:00:00.0";
                probe_options.validate();
            } else {
                guardian_options.validate();
            }
            if (!live || no_watchdog || (worker && (guardian_checkpoint.empty() || heartbeat_path.empty())))
                throw std::invalid_argument("Guardian requires live pool mining under its watchdog");
            if (!worker && (has("--guardian-checkpoint") || has("--guardian-nonce-first") || has("--guardian-nonce-stride")))
                throw std::invalid_argument("Guardian worker options require a supervised worker");
        }
        guardian_requested = guardian_requested || std::any_of(seen.begin(), seen.end(), [](auto key) {
            return key.starts_with("--guardian-");
        });
        const bool human = tst::console::human_output(console) && (live || console.output == "human");
        if (!human) std::fprintf(stderr, "dev_fee=0%%\n");
        for (const auto& warning : loaded.warnings)
            if (!human) std::osyncstream(std::cerr) << "warning=" << warning << '\n';
        if (!live && (workers_given || has("--pool-failover"))) throw std::invalid_argument("--cpu-workers and --pool-failover require --pool");
        if (worker && !live) throw std::invalid_argument("--worker requires --pool");
#if !defined(TST_SESSION_SHIP)
        if (workers_given) throw std::invalid_argument("--cpu-workers requires the release ship build");
#endif
        if (live) {
            if (has("--port") || !login_given || config.protocol.credentials.login.empty())
                throw std::invalid_argument("pool mode requires --login and takes its port from --pool HOST:PORT");
#if !defined(TST_SESSION_CUDA) && !defined(TST_SESSION_SHIP)
            throw std::invalid_argument("pool mode requires a TST_ENABLE_CUDA build");
#endif
            if ((config.duration_ms && *config.duration_ms == 0) ||
                (config.max_graphs && *config.max_graphs == 0) ||
                (config.max_submissions && *config.max_submissions == 0))
                throw std::invalid_argument("pool session limits must be positive");
            if (!password_given) config.protocol.credentials.password = "x";
            if (!has("--response-timeout-ms") && !configured_timeouts) config.protocol.response_timeout_ms = 2000;
            if (!has("--connect-timeout-ms") && !configured_timeouts) config.connect_timeout_ms = 3000;
            config.protocol.keepalive_ms = 30000;
            if (human) {
                config.protocol.human_events = true;
            } else {
                config.protocol.log = [](std::string_view event) { std::osyncstream(std::cerr) << event << '\n'; };
            }
            config.limits = {coin->algo.memory.native_workspace_limit, 1ULL << 40, 4};
        } else if (password_given || config.protocol.profile) {
            throw std::invalid_argument("--pass and --profile-pool require --pool");
        }
        if (!heartbeat_path.empty()) config.watchdog_heartbeat_path = heartbeat_path;
        const bool supervise = live && !worker && !no_watchdog;
        if (const auto* env = std::getenv("TST_MINER_CONFIG"); env && *env && !loaded.used_config)
            throw std::invalid_argument("configuration file from TST_MINER_CONFIG was not loaded");
        (void)engine_id;
        (void)memory_layout;
        if (tst::deviceselect::constellation_requested(settings)) {
            if (!live || worker)
                throw std::invalid_argument(
                    "multi-GPU/selected-device mining requires a live pool session and is not an internal worker option");
            if (save_preferences) {
                std::string error;
                if (!tst::config::write_preferences(loaded.preferences_path,
                        console_preferences(loaded, console), error))
                    throw std::invalid_argument("cannot save preferences: " + error);
            }
            std::signal(SIGINT, signal_handler);
            std::signal(SIGTERM, signal_handler);
            std::stop_source constellation_stop;
            std::jthread constellation_signals([&](std::stop_token token) {
                while (!token.stop_requested()) {
                    if (interrupted ||
                        (!heartbeat_path.empty() && tst::supervisor::stop_requested(heartbeat_path))) {
                        constellation_stop.request_stop();
                        return;
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(25));
                }
            });
            tst::constellation::session::Options options;
            options.settings = loaded.settings;
            options.run = config;
            options.console = console;
            options.mem_mode = memory_layout;
            options.config_path = loaded.used_config ? loaded.config_path.string() : std::string{};
            options.preferences_path = loaded.preferences_path;
            options.human = human;
            options.advanced_thermal = advanced_thermal;
            options.monitor_port = monitor_port;
            options.guardian_requested = guardian_requested;
            options.guardian = guardian_options;
            auto constellation_result = tst::constellation::session::run(
                std::move(options), constellation_stop.get_token());
            return constellation_result.exit_code;
        }
        if (human) {
#ifdef TST_SESSION_SHIP
            const char* engine = live ? "SWAP / CUCKAROO29S / SCH1-64K" : "SWAP / OFFLINE";
#else
            const char* engine = live ? "SWAP / CUCKAROO29S / CUDA" : "SWAP / OFFLINE";
#endif
            const auto pool = live ? config.pool_host + ":" + std::to_string(config.port) : "localhost simulation";
            auto warnings = loaded.warnings;
            if (!worker && !supervise)
                warnings.push_back("Pause/resume controls are unavailable without watchdog supervision");
            const auto summary = tst::config::redacted_banner_summary(settings, &loaded);
            if (save_preferences) {
                std::string error;
                if (!tst::config::write_preferences(loaded.preferences_path,
                        console_preferences(loaded, console), error))
                    throw std::invalid_argument("cannot save preferences: " + error);
            }
            tst::console::Startup startup;
            startup.engine = engine;
            startup.pool = pool;
            startup.worker = config.protocol.credentials.login;
            startup.cpu_workers = live ? config.cpu_workers : 0;
            startup.profile = settings.profile;
            startup.config_path = loaded.used_config ? loaded.config_path.string() : std::string{};
            startup.config_summary = summary;
            startup.warnings = std::move(warnings);
            startup.memory_layout = memory_layout;
            startup.guardian_state = guardian_requested ? "Armed" : "Off";
            const unsigned reported_observatory_port = monitor_port ? monitor_port : observatory_api_port;
            startup.observatory_state = reported_observatory_port
                ? "127.0.0.1:" + std::to_string(reported_observatory_port) : "Off";
            startup.advanced_thermal_state = advanced_thermal
                ? "Enabled (optional, display-only)" : "Disabled (optional)";
            try {
                const auto probe = tst::hardware::probe();
                startup.driver_compatibility = tst::hardware::driver_api_compatibility_text(probe);
                if (const auto* gpu = tst::hardware::primary_gpu(probe)) {
                    startup.gpu = gpu->name;
                    startup.architecture = "sm_" + std::to_string(gpu->compute_major) +
                        std::to_string(gpu->compute_minor);
                    const auto compatibility = tst::hardware::evaluate_launch_compatibility(probe, *gpu);
                    const auto qualification = tst::hardware::physical_qualification_text(
                        probe, *gpu);
                    startup.qualification = compatibility.kernel + "; " + qualification;
                    if (!compatibility.compatible && !compatibility.action.empty())
                        startup.qualification += "; " + compatibility.action;
                } else {
                    startup.qualification = probe.detail.empty()
                        ? "physical qualification not established" : probe.detail;
                }
            } catch (const std::exception& error) {
                startup.driver_compatibility = "unavailable (" + std::string(error.what()) + ")";
                startup.qualification = "physical qualification not established";
            }
            startup.guardian_hysteresis_c = guardian_options.hysteresis;
            if (guardian_requested) {
                startup.guardian_limits = {guardian_options.limits[0],
                    guardian_options.limits[1], guardian_options.limits[2]};
                startup.guardian_memory_junction_limit_c =
                    guardian_options.memory_junction_auto()
                        ? tst::guardian::default_memory_junction_c
                        : guardian_options.memory_junction_c;
            }
            if (guardian_requested && !tst::deviceselect::constellation_requested(settings)) {
                // Effective protection: which configured limits have a readable sensor right now.
                const auto coverage = tst::console::probe_guardian_thermal(guardian_options.pci);
                std::string detail;
                bool degraded = false;
                const auto add = [&](const char* name, unsigned limit, bool readable) {
                    if (!limit) return;
                    if (!detail.empty()) detail += ", ";
                    detail += std::string(name) + " " + std::to_string(limit) + " C" +
                        (readable ? "" : " (sensor unreadable)");
                    degraded = degraded || !readable;
                };
                add("core", guardian_options.limits[0], coverage.core);
                add("hotspot", guardian_options.limits[1], coverage.hotspot);
                add("memory", guardian_options.limits[2], coverage.memory);
                if (guardian_options.memory_junction_auto()) {
                    if (!detail.empty()) detail += ", ";
                    detail += "VRAM junction auto 95 C" +
                        std::string(coverage.memory_junction ? "" : " (sensor unavailable)");
                } else {
                    add("VRAM junction", guardian_options.memory_junction_c, coverage.memory_junction);
                }
                startup.guardian_detail = detail.empty() ? "no thermal limits configured" : detail;
                startup.guardian_degraded = degraded || detail.empty();
            }
            display = std::make_unique<tst::console::Display>(console, std::move(startup), supervise);
            if (!console_state.empty()) display->set_state_path(console_state);
            config.protocol.human_events = true;
            config.protocol.log = [&](std::string_view event) { display->event(event); };
        }
        if (!human && save_preferences) {
            std::string error;
            if (!tst::config::write_preferences(loaded.preferences_path,
                    console_preferences(loaded, console), error))
                throw std::invalid_argument("cannot save preferences: " + error);
        }
        std::signal(SIGINT,signal_handler); std::signal(SIGTERM,signal_handler);
        if (supervise) {
            const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
            const auto path = (std::filesystem::temp_directory_path() /
                ("tst-watchdog-" + std::to_string(stamp) + ".state")).string();
            const auto console_state_path = path + ".console";
            if (display) {
                std::string state_error;
                if (!write_console_state(console_state_path, console, state_error))
                    display->message("WARNING", "Console state could not be written: " + state_error);
                display->set_state_path(console_state_path);
            }
            const auto persist_console_preferences = [&] {
                std::string error;
                if (!tst::config::write_preferences(loaded.preferences_path,
                        console_preferences(loaded, console), error) && display)
                    display->message("WARNING", "Preferences could not be saved: " + error);
            };
            const auto sync_console_state = [&] {
                std::string error;
                if (!write_console_state(console_state_path, console, error) && display)
                    display->message("WARNING", "Console state could not be saved: " + error);
            };
            std::unique_ptr<ObservatoryChannel> channel;
            std::unique_ptr<tst::observatory::Store> store;
            std::unique_ptr<tst::node::Monitor> node_monitor;
            std::unique_ptr<tst::observatory::MonitorApi> monitor;
            std::unique_ptr<tst::stats::Store> persistent;
            std::mutex persistent_mutex;
            const bool history_requested = settings.statistics.history_enabled;
            const bool need_store = monitor_port || persistent_stats || display != nullptr || settings.node.enabled;
            auto coord_info = coordinator_info(settings, engine_id, guardian_requested, !no_watchdog,
                settings.node.enabled, persistent_stats && history_requested);
            if (need_store) {
                channel = std::make_unique<ObservatoryChannel>(path + ".observatory");
                observatory_state = channel->path();
                store = std::make_unique<tst::observatory::Store>(true, guardian_requested);
                store->metadata(miner_metadata_json(settings, engine_id, true,
                    persistent_stats && history_requested));
                if (settings.node.enabled) {
                    tst::node::Options node_options;
                    node_options.enabled = true;
                    node_options.endpoint = settings.node.endpoint;
                    node_options.poll_interval_ms = settings.node.poll_interval_ms;
                    node_options.allow_lan = settings.node.allow_lan;
                    node_options.confirmation_threshold = settings.node.confirmation_threshold;
                    auto* store_ptr = store.get();
                    node_monitor = std::make_unique<tst::node::Monitor>(node_options,
                        [store_ptr](std::string_view json) { store_ptr->node(json); });
                } else {
                    store->node(tst::node::disabled_json("node monitoring disabled by configuration"));
                }
                if (monitor_port) {
                    tst::observatory::ApiOptions api;
                    api.electricity_rate_per_kwh = settings.statistics.electricity_rate_per_kwh;
                    api.currency = settings.statistics.currency;
                    api.history_json = [&]() -> std::string {
                        std::lock_guard lock(persistent_mutex);
                        if (persistent && persistent->history_enabled()) return persistent->history_json();
                        return {};
                    };
                    api.history_csv = [&]() -> std::string {
                        std::lock_guard lock(persistent_mutex);
                        if (persistent && persistent->history_enabled()) return persistent->history_csv();
                        return {};
                    };
                    api.statistics_json = [&]() -> std::string {
                        std::lock_guard lock(persistent_mutex);
                        if (persistent) return persistent->json();
                        return {};
                    };
                    api.coordinator_json = [&]() -> std::string {
                        return tst::coordinator::json(store->response(observatory_state), coord_info);
                    };
                    monitor = std::make_unique<tst::observatory::MonitorApi>(
                        monitor_port, *store, observatory_state, std::move(api));
                }
            }
            std::vector<std::string> child;
            child.push_back(tst::supervisor::self_executable());
            for (int i=1; i<argc; ++i) {
                const std::string_view key(argv[i]);
                if (key == "--worker" || key == "--no-watchdog" || key == "--save-preferences") continue;
                if (key == "--watchdog-timeout-ms" || key == "--watchdog-max-restarts" ||
                    key == "--watchdog-heartbeat" || key == "--monitor-port" ||
                    key == "--observatory-state" || key == "--console-state" ||
                    key == "--observatory-api-port") { ++i; continue; }
                child.emplace_back(argv[i]);
                if (key != "--run" && key != "--profile-pool" && key != "--telemetry-json" &&
                    key != "--advanced-thermal" && key != "--persist-stats" &&
                    key != "--save-preferences" && i + 1 < argc)
                    child.emplace_back(argv[++i]);
            }
            if (config_max_graphs && !has("--max-graphs") && config.max_graphs) {
                child.emplace_back("--max-graphs");
                child.emplace_back(std::to_string(*config.max_graphs));
            }
            if (config_shares && !has("--shares") && config.max_submissions) {
                child.emplace_back("--shares");
                child.emplace_back(std::to_string(*config.max_submissions));
            }
            child.emplace_back("--worker");
            child.emplace_back("--watchdog-heartbeat");
            child.emplace_back(path);
            if (store) {
                child.emplace_back("--observatory-state");
                child.emplace_back(observatory_state.string());
            }
            child.emplace_back("--console-state");
            child.emplace_back(console_state_path);
            if (monitor) {
                child.emplace_back("--observatory-api-port");
                child.emplace_back(std::to_string(monitor_port));
            }
            tst::supervisor::Policy policy;
            policy.timeout_ms = watchdog_timeout_ms;
            policy.max_restarts = watchdog_max_restarts;
            if (display) {
                policy.log = [&](std::string_view event) { display->event(event); };
            } else {
                policy.log = [](std::string_view event) { std::osyncstream(std::cerr) << event << '\n'; };
                std::fprintf(stderr, "watchdog=on timeout_ms=%u max_restarts=%u\n",
                             watchdog_timeout_ms, watchdog_max_restarts);
            }
            if (store) {
                auto log = std::move(policy.log);
                policy.log = [&, log](std::string_view event) {
                    store->event(event);
                    if (log) log(event);
                };
            }
            std::unique_ptr<tst::guardian::Guardian> guardian;
            if (guardian_requested) {
                guardian_options.graph_limit = config.max_graphs;
                guardian_options.share_limit = config.max_submissions;
                guardian = std::make_unique<tst::guardian::Guardian>(guardian_options, path + ".stats", policy.log);
                if (!display) std::osyncstream(std::cerr) << "guardian_dir=" << guardian->directory().string() << '\n';
                guardian->attach(policy);
            }
            bool persistent_warning_sent = false;
            const auto now_unix_ms = [] {
                return std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::system_clock::now().time_since_epoch()).count();
            };
            if (persistent_stats) {
                persistent = std::make_unique<tst::stats::Store>(stats_path);
                const auto loaded_ok = persistent->load();
                persistent->configure_history(settings.statistics.history_interval_ms,
                    settings.statistics.history_retention_ms, settings.statistics.history_max_samples);
                persistent->set_electricity(settings.statistics.electricity_rate_per_kwh,
                    settings.statistics.currency);
                persistent->set_history_enabled(history_requested);
                if (!loaded_ok && persistent->recovered_corrupt()) {
                    const auto warning = "Corrupted statistics recovered: " + persistent->last_error();
                    if (display) display->message("WARNING", warning);
                    else std::osyncstream(std::cerr) << "warning=" << warning << '\n';
                }
                if (!persistent->begin_session(now_unix_ms())) {
                    const auto warning = "Persistent statistics could not be written: " + persistent->last_error();
                    if (display) display->message("WARNING", warning);
                    else std::osyncstream(std::cerr) << "warning=" << warning << '\n';
                    persistent_warning_sent = true;
                }
                if (persistent_warning_sent) persistent.reset();
                coord_info.history_enabled = persistent != nullptr && history_requested;
                if (store) store->metadata(miner_metadata_json(settings, engine_id, true,
                    persistent != nullptr && history_requested));
            }
            unsigned current_attempt = 0;
            bool attempt_recorded = false;
            if (store) {
                auto prepare = std::move(policy.prepare);
                auto stopped = std::move(policy.worker_stopped);
                policy.prepare = [&, prepare](auto& args, unsigned attempt) {
                    std::filesystem::remove(observatory_state);
                    store->worker_started(attempt);
                    current_attempt = attempt;
                    attempt_recorded = false;
                    if (prepare) prepare(args, attempt);
                };
                policy.worker_stopped = [&, stopped](int code) {
                    store->worker_stopped(observatory_state);
                    {
                        std::lock_guard lock(persistent_mutex);
                        if (persistent && !attempt_recorded) {
                            if (auto totals = store->take_last_attempt()) {
                                if (persistent->record_attempt(current_attempt, *totals) && !persistent->save()) {
                                    const auto warning = "Persistent statistics save failed: " + persistent->last_error();
                                    if (display) display->message("WARNING", warning);
                                    else std::osyncstream(std::cerr) << "warning=" << warning << '\n';
                                    persistent.reset();
                                }
                            }
                            attempt_recorded = true;
                        }
                    }
                    if (stopped) stopped(code);
                };
            }
            std::atomic<bool> operator_pause{false};
            if (!guardian) {
                auto base_gate = policy.gate;
                policy.gate = [&, base_gate](bool running) -> tst::supervisor::Gate {
                    if (base_gate) {
                        const auto gate = base_gate(running);
                        if (gate.action != tst::supervisor::Action::run) return gate;
                    }
                    if (operator_pause.load()) return {tst::supervisor::Action::pause, "operator_pause"};
                    return {};
                };
            }
            tst::console::PanelContext panel_context;
            panel_context.engine = engine_id;
            panel_context.profile = settings.profile;
            panel_context.config_path = loaded.used_config ? loaded.config_path.string() : std::string{};
            panel_context.cpu_workers = config.cpu_workers;
            panel_context.endpoint = live ? config.pool_host + ":" + std::to_string(config.port)
                                              : std::string("localhost simulation");
            panel_context.worker = config.protocol.credentials.login;
            panel_context.memory_layout = memory_layout;
            panel_context.guardian_enabled = guardian_requested;
            if (guardian) panel_context.guardian_directory = guardian->directory().string();
            panel_context.guardian_limits = {guardian_options.limits[0], guardian_options.limits[1], guardian_options.limits[2]};
            panel_context.guardian_memory_junction_limit_c = guardian_requested
                ? (guardian_options.memory_junction_auto()
                    ? tst::guardian::default_memory_junction_c
                    : guardian_options.memory_junction_c) : 0;
            panel_context.guardian_hysteresis_c = guardian_options.hysteresis;
            panel_context.watchdog_enabled = !no_watchdog;
            panel_context.interactive = true;
            panel_context.supervised = true;
            panel_context.persistent_stats = persistent != nullptr;
            panel_context.stats_path = stats_path;
            panel_context.history_enabled = persistent != nullptr && history_requested;
            panel_context.electricity_rate_per_kwh = settings.statistics.electricity_rate_per_kwh;
            panel_context.currency = settings.statistics.currency;
            panel_context.width = tst::console::style::terminal_width();
            panel_context.unicode = tst::console::style::use_unicode(console.unicode);
            panel_context.accepted_notifications = console.accepted_notifications;
            panel_context.job_notifications = console.job_notifications;
            panel_context.compact = console.compact;
            panel_context.verbosity = verbosity_name(console.verbosity);
            const bool interactive = human && console.output != "json" &&
                tst::console::style::terminal(false) && tst::console::style::terminal(true);
            tst::console::Keyboard keyboard([&](tst::console::Key key) {
                const auto title = [&](const char* fallback) {
                    switch (key) {
                    case tst::console::Key::gpu: return std::string("GPU");
                    case tst::console::Key::energy: return std::string("ENERGY");
                    case tst::console::Key::shares: return std::string("SHARES");
                    case tst::console::Key::network: return std::string("NETWORK");
                    case tst::console::Key::tuning: return std::string("ENGINE");
                    case tst::console::Key::help: return std::string("HELP");
                    default: return std::string(fallback);
                    }
                };
                switch (key) {
                case tst::console::Key::graph:
                    if (display) {
                        const auto telemetry = store ? store->response(observatory_state) : std::string{};
                        if (telemetry.empty()) display->dashboard();
                        else display->dashboard(telemetry);
                    }
                    break;
                case tst::console::Key::gpu:
                case tst::console::Key::energy:
                case tst::console::Key::shares:
                case tst::console::Key::network:
                case tst::console::Key::tuning:
                case tst::console::Key::help: {
                    if (!display) break;
                    char character = 'G';
                    switch (key) {
                    case tst::console::Key::gpu: character = 'G'; break;
                    case tst::console::Key::energy: character = 'E'; break;
                    case tst::console::Key::shares: character = 'S'; break;
                    case tst::console::Key::network: character = 'N'; break;
                    case tst::console::Key::tuning: character = 'T'; break;
                    default: character = '?'; break;
                    }
                    panel_context.width = tst::console::style::terminal_width();
                    panel_context.unicode = tst::console::style::use_unicode(console.unicode);
                    panel_context.accepted_notifications = console.accepted_notifications;
                    panel_context.job_notifications = console.job_notifications;
                    panel_context.compact = console.compact;
                    panel_context.verbosity = verbosity_name(console.verbosity);
                    const auto telemetry = store ? store->response(observatory_state) : std::string{};
                    display->panel(title("INFO"), tst::console::render_panel(character, telemetry, panel_context, console));
                    break;
                }
                case tst::console::Key::accepted_toggle:
                    console.accepted_notifications = !console.accepted_notifications;
                    panel_context.accepted_notifications = console.accepted_notifications;
                    if (display) {
                        display->set_accepted_notifications(console.accepted_notifications);
                        display->message("CONSOLE", std::string("Accepted shares ") +
                            (console.accepted_notifications ? "On" : "Off"));
                    }
                    sync_console_state();
                    persist_console_preferences();
                    break;
                case tst::console::Key::job_toggle:
                    console.job_notifications = !console.job_notifications;
                    panel_context.job_notifications = console.job_notifications;
                    if (display) {
                        display->set_job_notifications(console.job_notifications);
                        display->message("CONSOLE", std::string("New jobs ") +
                            (console.job_notifications ? "On" : "Off"));
                    }
                    sync_console_state();
                    persist_console_preferences();
                    break;
                case tst::console::Key::verbosity_cycle:
                    console.verbosity = console.verbosity == tst::console::Verbosity::quiet
                        ? tst::console::Verbosity::normal
                        : console.verbosity == tst::console::Verbosity::normal
                            ? tst::console::Verbosity::verbose
                            : tst::console::Verbosity::quiet;
                    console.event_verbosity = console.verbosity;
                    panel_context.verbosity = verbosity_name(console.verbosity);
                    if (display) {
                        display->set_event_verbosity(console.verbosity);
                        display->message("CONSOLE", "Verbosity " + verbosity_name(console.verbosity));
                    }
                    sync_console_state();
                    persist_console_preferences();
                    break;
                case tst::console::Key::compact_toggle:
                    console.compact = !console.compact;
                    panel_context.compact = console.compact;
                    if (display) {
                        display->set_compact(console.compact);
                        display->message("CONSOLE", std::string("Display ") +
                            (console.compact ? "compact" : "detailed"));
                    }
                    sync_console_state();
                    persist_console_preferences();
                    break;
                case tst::console::Key::pause:
                    if (guardian) {
                        if (!guardian->pause() && display) display->message("ERROR", "Operator pause could not be requested");
                        else if (display) display->message("CONTROL", "Operator pause requested; thermal/safety pauses retain precedence");
                    } else {
                        operator_pause.store(true);
                        if (display) display->message("CONTROL", "Operator pause requested");
                    }
                    break;
                case tst::console::Key::resume:
                    if (guardian) {
                        if (!guardian->resume() && display) display->message("ERROR", "Operator resume could not be requested");
                        else if (display) display->message("CONTROL", "Operator resume requested; thermal/safety pauses retain precedence");
                    } else {
                        operator_pause.store(false);
                        if (display) display->message("CONTROL", "Operator resume requested");
                    }
                    break;
                case tst::console::Key::quit:
                    keyboard_quit.store(true);
                    if (display) display->message("CONTROL", "Graceful shutdown requested");
                    break;
                default: break;
                }
            });
            std::atomic<bool> history_save_ok{true};
            std::jthread history_thread;
            if (persistent && history_requested && store) {
                history_thread = std::jthread([&](std::stop_token stop) {
                    const auto interval = std::chrono::milliseconds(settings.statistics.history_interval_ms);
                    while (!stop.stop_requested()) {
                        const auto until = std::chrono::steady_clock::now() + interval;
                        while (!stop.stop_requested() && std::chrono::steady_clock::now() < until) {
                            const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
                                until - std::chrono::steady_clock::now());
                            std::this_thread::sleep_for(std::min(remaining, std::chrono::milliseconds(50)));
                        }
                        if (stop.stop_requested()) break;
                        try {
                            const auto telemetry = store->response(observatory_state);
                            auto sample = tst::stats::parse_history_sample(telemetry, now_unix_ms());
                            if (!sample.telemetry_available) continue;
                            std::lock_guard lock(persistent_mutex);
                            if (!persistent) break;
                            persistent->record_history_sample(sample);
                            if (!persistent->save() && history_save_ok.exchange(false)) {
                                const auto warning = "Historical telemetry save failed: " + persistent->last_error();
                                if (display) display->message("WARNING", warning);
                                else std::osyncstream(std::cerr) << "warning=" << warning << '\n';
                            }
                        } catch (const std::exception&) {}
                    }
                });
            }
            const bool keyboard_active = !worker && interactive && keyboard.start();
            const auto outcome = tst::supervisor::run(child, path, config.duration_ms, "--duration-ms",
                policy, [&] { return interrupted != 0 || keyboard_quit.load(); });
            keyboard.stop();
            if (history_thread.joinable()) {
                history_thread.request_stop();
                history_thread.join();
            }
            std::error_code ignored;
            std::filesystem::remove(path, ignored);
            if (guardian) guardian->finish(outcome);
            if (persistent) {
                std::lock_guard lock(persistent_mutex);
                if (persistent->finish_session(outcome.cancelled ? "cancelled" : outcome.reason, now_unix_ms()) == false) {
                    const auto warning = "Persistent statistics finalization failed: " + persistent->last_error();
                    if (display) display->message("WARNING", warning);
                    else std::osyncstream(std::cerr) << "warning=" << warning << '\n';
                }
            }
            (void)keyboard_active;
            if (store) {
                store->stopped(outcome.cancelled ? "cancelled" : outcome.reason);
                monitor.reset();
            }
            if (display && !outcome.cancelled && outcome.exit_code != 0) {
                if (outcome.reason == "solver_recovery_failed")
                    display->message("ERROR", "Solver recovery failed after " +
                        std::to_string(outcome.recoveries) + " bounded attempt(s); worker stopped");
                else
                    display->message("ERROR", "Watchdog stopped: " + outcome.reason);
            } else if (!display && !outcome.cancelled && outcome.exit_code != 0) {
                std::osyncstream(std::cerr) << "watchdog_stopped=" << outcome.reason << '\n';
            }
            return outcome.cancelled ? 130 : outcome.exit_code;
        }
        if (guardian_requested) {
            if (!guardian_options.pci.empty()) {
                auto driver = tst::cuda::native_driver();
                driver->initialize();
                const auto detected = tst::guardian::canonical_pci(driver->device_info(0).pci_bus_id);
                if (detected != guardian_options.pci)
                    throw std::invalid_argument("Guardian PCI does not match the CUDA mining device");
            }
            config.checkpoint = [&](const auto& statistics, auto elapsed, auto mining, auto reason) {
                tst::guardian::checkpoint(guardian_checkpoint, statistics, elapsed, mining, reason);
            };
        }
        std::stop_source source;
        std::jthread signals([&source, &heartbeat_path, &keyboard_quit](std::stop_token token) {
            while (!token.stop_requested()) {
                if (interrupted || keyboard_quit.load() ||
                    (!heartbeat_path.empty() && tst::supervisor::stop_requested(heartbeat_path))) {
                    source.request_stop();
                    return;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(25));
            }
        });
        std::mutex latest_mutex;
        std::string latest_telemetry;
        std::unique_ptr<tst::stats::Store> persistent_worker;
        std::mutex persistent_worker_mutex;
        const bool history_requested = settings.statistics.history_enabled;
        auto coord_info = coordinator_info(settings, engine_id, guardian_requested, !no_watchdog,
            settings.node.enabled, persistent_stats && history_requested);
        const auto now_unix_ms = [] {
            return std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::system_clock::now().time_since_epoch()).count();
        };
        if (persistent_stats && !worker) {
            persistent_worker = std::make_unique<tst::stats::Store>(stats_path);
            const auto loaded_ok = persistent_worker->load();
            persistent_worker->configure_history(settings.statistics.history_interval_ms,
                settings.statistics.history_retention_ms, settings.statistics.history_max_samples);
            persistent_worker->set_electricity(settings.statistics.electricity_rate_per_kwh,
                settings.statistics.currency);
            persistent_worker->set_history_enabled(history_requested);
            if (!loaded_ok && persistent_worker->recovered_corrupt()) {
                const auto warning = "Corrupted statistics recovered: " + persistent_worker->last_error();
                if (display) display->message("WARNING", warning);
                else std::osyncstream(std::cerr) << "warning=" << warning << '\n';
            }
            if (!persistent_worker->begin_session(now_unix_ms())) {
                const auto warning = "Persistent statistics could not be written: " + persistent_worker->last_error();
                if (display) display->message("WARNING", warning);
                else std::osyncstream(std::cerr) << "warning=" << warning << '\n';
                persistent_worker.reset();
            }
            coord_info.history_enabled = persistent_worker != nullptr && history_requested;
        }
        std::unique_ptr<tst::observatory::Store> store;
        std::unique_ptr<tst::node::Monitor> node_monitor;
        std::unique_ptr<tst::observatory::MonitorApi> monitor;
        const bool need_direct_store = !worker && (monitor_port || settings.node.enabled || persistent_stats);
        if (need_direct_store) {
            store = std::make_unique<tst::observatory::Store>(false, false);
            store->metadata(miner_metadata_json(settings, engine_id, false,
                persistent_worker != nullptr && history_requested));
            if (settings.node.enabled) {
                tst::node::Options node_options;
                node_options.enabled = true;
                node_options.endpoint = settings.node.endpoint;
                node_options.poll_interval_ms = settings.node.poll_interval_ms;
                node_options.allow_lan = settings.node.allow_lan;
                node_options.confirmation_threshold = settings.node.confirmation_threshold;
                auto* store_ptr = store.get();
                node_monitor = std::make_unique<tst::node::Monitor>(node_options,
                    [store_ptr](std::string_view json) { store_ptr->node(json); });
            } else {
                store->node(tst::node::disabled_json("node monitoring disabled by configuration"));
            }
            if (monitor_port) {
                tst::observatory::ApiOptions api;
                api.electricity_rate_per_kwh = settings.statistics.electricity_rate_per_kwh;
                api.currency = settings.statistics.currency;
                api.history_json = [&]() -> std::string {
                    std::lock_guard lock(persistent_worker_mutex);
                    if (persistent_worker && persistent_worker->history_enabled())
                        return persistent_worker->history_json();
                    return {};
                };
                api.history_csv = [&]() -> std::string {
                    std::lock_guard lock(persistent_worker_mutex);
                    if (persistent_worker && persistent_worker->history_enabled())
                        return persistent_worker->history_csv();
                    return {};
                };
                api.statistics_json = [&]() -> std::string {
                    std::lock_guard lock(persistent_worker_mutex);
                    if (persistent_worker) return persistent_worker->json();
                    return {};
                };
                api.coordinator_json = [&]() -> std::string {
                    return tst::coordinator::json(store->response(), coord_info);
                };
                monitor = std::make_unique<tst::observatory::MonitorApi>(
                    monitor_port, *store, std::filesystem::path{}, std::move(api));
            }
        }
        std::atomic<bool> rate_limited{false};
        std::optional<double> initial_power_limit;
        std::unique_ptr<tst::observatory::Feed> feed;
        if (live || display || monitor || store || telemetry_json || !observatory_state.empty()) {
            feed = std::make_unique<tst::observatory::Feed>(config.report_interval_ms,
                [&](const tst::observatory::Snapshot& snapshot, bool report) {
                    bool limited = false;
                    if (!snapshot.devices.empty()) {
                        const auto& board = snapshot.devices.front().board;
                        if (!board.telemetry_stale) {
                            if (!initial_power_limit && board.enforced_power_limit_w)
                                initial_power_limit = board.enforced_power_limit_w;
                            limited = board.thermal_throttle || (initial_power_limit && board.enforced_power_limit_w &&
                                *board.enforced_power_limit_w < *initial_power_limit * 0.95);
                        }
                    }
                    rate_limited.store(limited);
                    auto json = std::string{};
                    if (display || store || !observatory_state.empty() || telemetry_json) {
                        json = tst::observatory::json(snapshot);
                        if (report && display) {
                            {
                                std::lock_guard lock(latest_mutex);
                                latest_telemetry = json;
                            }
                            display->stats(snapshot);
                        }
                        if (store) store->worker(json);
                        if (!observatory_state.empty()) tst::observatory::write_snapshot(observatory_state, json);
                        if (telemetry_json && report)
                            std::osyncstream(std::cerr) << "{\"event\":\"telemetry\",\"schema_version\":1,\"worker\":"
                                                        << json << "}\n";
                    }
                }, advanced_thermal);
            if (feed) feed->guardian(guardian_requested ? "armed" : "disabled");
            config.telemetry = [&](const auto& snapshot) { feed->submit(snapshot); };
            config.productive_rate_limited = [&] { return rate_limited.load(); };
        }
        DeviceDisplay describe_device;
        if (feed) describe_device = [&](tst::console::Device device) {
            feed->device(device);
            if (display) display->device(std::move(device));
        };
        if (describe_device && !live) describe_device({"CPU reference", {}, {}, {}, "cpu_reference"});
#if defined(TST_SESSION_CUDA) && !defined(TST_SESSION_SHIP)
        if (describe_device && live) {
            tst::console::Device device;
            try {
                auto driver = tst::cuda::native_driver();
                driver->initialize();
                const auto gpu = driver->device_info(0);
                device = {gpu.name, "sm_" + std::to_string(gpu.compute_major) + std::to_string(gpu.compute_minor),
                    gpu.pci_bus_id, {}};
            } catch (const tst::cuda::Error&) {}
            describe_device(std::move(device));
        }
#endif
        tst::console::PanelContext panel_context;
        panel_context.engine = engine_id;
        panel_context.profile = settings.profile;
        panel_context.config_path = loaded.used_config ? loaded.config_path.string() : std::string{};
        panel_context.cpu_workers = config.cpu_workers;
        panel_context.endpoint = live ? config.pool_host + ":" + std::to_string(config.port)
                                          : std::string("localhost simulation");
        panel_context.worker = config.protocol.credentials.login;
        panel_context.memory_layout = memory_layout;
        panel_context.guardian_enabled = guardian_requested;
        panel_context.guardian_limits = {guardian_options.limits[0], guardian_options.limits[1], guardian_options.limits[2]};
        panel_context.guardian_memory_junction_limit_c = guardian_requested
            ? (guardian_options.memory_junction_auto()
                ? tst::guardian::default_memory_junction_c
                : guardian_options.memory_junction_c) : 0;
        panel_context.guardian_hysteresis_c = guardian_options.hysteresis;
        panel_context.watchdog_enabled = !no_watchdog;
        panel_context.interactive = true;
        panel_context.supervised = false;
        panel_context.persistent_stats = persistent_worker != nullptr;
        panel_context.stats_path = stats_path;
        panel_context.history_enabled = persistent_worker != nullptr && history_requested;
        panel_context.electricity_rate_per_kwh = settings.statistics.electricity_rate_per_kwh;
        panel_context.currency = settings.statistics.currency;
        const bool interactive = human && console.output != "json" &&
            tst::console::style::terminal(false) && tst::console::style::terminal(true);
        tst::console::Keyboard keyboard([&](tst::console::Key key) {
            switch (key) {
            case tst::console::Key::graph:
                if (display) {
                    std::string telemetry;
                    if (store) telemetry = store->response();
                    else {
                        std::lock_guard lock(latest_mutex);
                        telemetry = latest_telemetry;
                    }
                    if (telemetry.empty()) display->dashboard();
                    else display->dashboard(telemetry);
                }
                break;
            case tst::console::Key::gpu:
            case tst::console::Key::energy:
            case tst::console::Key::shares:
            case tst::console::Key::network:
            case tst::console::Key::tuning:
            case tst::console::Key::help: {
                if (!display) break;
                char character = 'G';
                const char* title = "INFO";
                switch (key) {
                case tst::console::Key::gpu: character = 'G'; title = "GPU"; break;
                case tst::console::Key::energy: character = 'E'; title = "ENERGY"; break;
                case tst::console::Key::shares: character = 'S'; title = "SHARES"; break;
                case tst::console::Key::network: character = 'N'; title = "NETWORK"; break;
                case tst::console::Key::tuning: character = 'T'; title = "ENGINE"; break;
                default: character = '?'; title = "HELP"; break;
                }
                std::string telemetry;
                if (store) telemetry = store->response();
                else {
                    std::lock_guard lock(latest_mutex);
                    telemetry = latest_telemetry;
                }
                panel_context.width = tst::console::style::terminal_width();
                panel_context.unicode = tst::console::style::use_unicode(console.unicode);
                panel_context.accepted_notifications = console.accepted_notifications;
                panel_context.job_notifications = console.job_notifications;
                panel_context.compact = console.compact;
                panel_context.verbosity = verbosity_name(console.verbosity);
                display->panel(title, tst::console::render_panel(character, telemetry, panel_context, console));
                break;
            }
            case tst::console::Key::accepted_toggle:
                console.accepted_notifications = !console.accepted_notifications;
                panel_context.accepted_notifications = console.accepted_notifications;
                if (display) {
                    display->set_accepted_notifications(console.accepted_notifications);
                    display->message("CONSOLE", std::string("Accepted shares ") +
                        (console.accepted_notifications ? "On" : "Off"));
                }
                {
                    std::string error;
                    if (!tst::config::write_preferences(loaded.preferences_path,
                            console_preferences(loaded, console), error) && display)
                        display->message("WARNING", "Preferences could not be saved: " + error);
                }
                break;
            case tst::console::Key::job_toggle:
                console.job_notifications = !console.job_notifications;
                panel_context.job_notifications = console.job_notifications;
                if (display) {
                    display->set_job_notifications(console.job_notifications);
                    display->message("CONSOLE", std::string("New jobs ") +
                        (console.job_notifications ? "On" : "Off"));
                }
                {
                    std::string error;
                    if (!tst::config::write_preferences(loaded.preferences_path,
                            console_preferences(loaded, console), error) && display)
                        display->message("WARNING", "Preferences could not be saved: " + error);
                }
                break;
            case tst::console::Key::verbosity_cycle:
                console.verbosity = console.verbosity == tst::console::Verbosity::quiet
                    ? tst::console::Verbosity::normal
                    : console.verbosity == tst::console::Verbosity::normal
                        ? tst::console::Verbosity::verbose
                        : tst::console::Verbosity::quiet;
                console.event_verbosity = console.verbosity;
                panel_context.verbosity = verbosity_name(console.verbosity);
                if (display) {
                    display->set_event_verbosity(console.verbosity);
                    display->message("CONSOLE", "Verbosity " + verbosity_name(console.verbosity));
                }
                {
                    std::string error;
                    if (!tst::config::write_preferences(loaded.preferences_path,
                            console_preferences(loaded, console), error) && display)
                        display->message("WARNING", "Preferences could not be saved: " + error);
                }
                break;
            case tst::console::Key::compact_toggle:
                console.compact = !console.compact;
                panel_context.compact = console.compact;
                if (display) {
                    display->set_compact(console.compact);
                    display->message("CONSOLE", std::string("Display ") +
                        (console.compact ? "compact" : "detailed"));
                }
                {
                    std::string error;
                    if (!tst::config::write_preferences(loaded.preferences_path,
                            console_preferences(loaded, console), error) && display)
                        display->message("WARNING", "Preferences could not be saved: " + error);
                }
                break;
            case tst::console::Key::pause:
                if (display) display->message("WARNING", "Pause unavailable: this session is not supervised by the watchdog; remove --no-watchdog to pause safely");
                break;
            case tst::console::Key::resume:
                if (display) display->message("WARNING", "Resume unavailable: this session is not supervised by the watchdog");
                break;
            case tst::console::Key::quit:
                keyboard_quit.store(true);
                source.request_stop();
                if (display) display->message("CONTROL", "Graceful shutdown requested");
                break;
            default: break;
            }
        });
        std::atomic<bool> history_save_ok{true};
        std::jthread history_thread;
        if (persistent_worker && history_requested && !worker) {
            history_thread = std::jthread([&](std::stop_token stop) {
                const auto interval = std::chrono::milliseconds(settings.statistics.history_interval_ms);
                while (!stop.stop_requested()) {
                    const auto until = std::chrono::steady_clock::now() + interval;
                    while (!stop.stop_requested() && std::chrono::steady_clock::now() < until) {
                        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
                            until - std::chrono::steady_clock::now());
                        std::this_thread::sleep_for(std::min(remaining, std::chrono::milliseconds(50)));
                    }
                    if (stop.stop_requested()) break;
                    try {
                        std::string telemetry;
                        if (store) telemetry = store->response();
                        else {
                            std::lock_guard lock(latest_mutex);
                            telemetry = latest_telemetry;
                        }
                        auto sample = tst::stats::parse_history_sample(telemetry, now_unix_ms());
                        if (!sample.telemetry_available) continue;
                        std::lock_guard lock(persistent_worker_mutex);
                        if (!persistent_worker) break;
                        persistent_worker->record_history_sample(sample);
                        if (!persistent_worker->save() && history_save_ok.exchange(false)) {
                            const auto warning = "Historical telemetry save failed: " + persistent_worker->last_error();
                            if (display) display->message("WARNING", warning);
                            else std::osyncstream(std::cerr) << "warning=" << warning << '\n';
                        }
                    } catch (const std::exception&) {}
                }
            });
        }
        const bool keyboard_active = !worker && interactive && keyboard.start();
        (void)keyboard_active;
        const auto result = [&] {
            if (!live) return run_local(config,tst::solver::CpuReferenceSolver{},source.get_token());
            switch (coin->algo.kernels) {
            case tst::Algo::Kernels::swap_cuckaroo29s:
#ifdef TST_SESSION_SHIP
#if X10_MEM8
                return run_pool(config,ship_pool_pipeline(config.cpu_workers,mem_mode,describe_device,human),source.get_token());
#else
                return run_pool(config,ship_pool_pipeline(config.cpu_workers,describe_device,human),source.get_token());
#endif
#else
                return run_pool(config,tst::cuda::CudaSolver{},source.get_token());
#endif
            }
            throw std::invalid_argument("coin has no solver backend");
        }();
        keyboard.stop();
        feed.reset();
        if (history_thread.joinable()) {
            history_thread.request_stop();
            history_thread.join();
        }
        if (persistent_worker) {
            tst::observatory::AttemptTotals attempt;
            {
                std::lock_guard lock(latest_mutex);
                if (latest_telemetry.size() && latest_telemetry.size() <= 32768) {
                    if (auto parsed = tst::observatory::attempt_totals(latest_telemetry)) attempt = *parsed;
                    else {
                        attempt.graphs_completed = result.statistics.useful_graphs_completed;
                        attempt.solver_completed = result.statistics.solver_graphs_completed;
                        attempt.accepted = result.statistics.accepted;
                        attempt.rejected = result.statistics.rejected;
                        attempt.stale = result.statistics.remote_stale;
                        attempt.lost = result.statistics.lost_submissions;
                        attempt.submissions = result.statistics.submissions;
                        attempt.elapsed_ms = static_cast<std::uint64_t>(result.elapsed_seconds * 1000.0);
                    }
                } else {
                    attempt.graphs_completed = result.statistics.useful_graphs_completed;
                    attempt.solver_completed = result.statistics.solver_graphs_completed;
                    attempt.accepted = result.statistics.accepted;
                    attempt.rejected = result.statistics.rejected;
                    attempt.stale = result.statistics.remote_stale;
                    attempt.lost = result.statistics.lost_submissions;
                    attempt.submissions = result.statistics.submissions;
                    attempt.elapsed_ms = static_cast<std::uint64_t>(result.elapsed_seconds * 1000.0);
                }
            }
            {
                std::lock_guard lock(persistent_worker_mutex);
                persistent_worker->record_attempt(0, attempt);
                if (!persistent_worker->finish_session(result.reason, now_unix_ms())) {
                    const auto warning = "Persistent statistics finalization failed: " + persistent_worker->last_error();
                    if (display) display->message("WARNING", warning);
                    else std::osyncstream(std::cerr) << "warning=" << warning << '\n';
                }
            }
        }
        if (store) {
            store->worker_stopped();
            store->stopped(result.reason);
        }
        const auto& s = result.statistics;
        if (!human) {
            std::cout << std::setprecision(9)
                      << (live ? "{\"offline\":false" : "{\"offline\":true,\"mainnet_validation\":false")
                      << ",\"reason\":\"" << result.reason
                      << "\",\"elapsed_seconds\":" << result.elapsed_seconds
                      << ",\"dev_fee_percent\":0";
#define STAT(name) std::cout << ",\"" #name "\":" << s.name
            STAT(connections); STAT(reconnects); STAT(authentications); STAT(authentication_failures);
            STAT(jobs); STAT(replacements); STAT(duplicate_jobs); STAT(submissions); STAT(accepted); STAT(rejected);
            STAT(remote_stale); STAT(stale_dropped); STAT(late_responses); STAT(lost_submissions); STAT(ignored_responses);
            STAT(share_queue_full); STAT(timeouts); STAT(protocol_errors); STAT(keepalives); STAT(pool_switches); STAT(pool_failures);
            STAT(graphs_started); STAT(graphs_completed);
            STAT(solver_retries); STAT(solver_fallbacks); STAT(solver_fault_mask);
            STAT(solutions);
            STAT(graphs_superseded); STAT(graphs_superseded_completed);
            STAT(superseded_trim_seconds); STAT(superseded_search_seconds); STAT(superseded_recovery_seconds);
            STAT(candidates); STAT(workspace_peak_bytes);
#undef STAT
            std::cout << "}\n";
        }
        const bool completed = result.reason == "submission_limit" ||
            (live && s.jobs && s.graphs_completed && (result.reason == "duration_limit" || result.reason == "graph_limit"));
        if (worker && config.max_reconnects && (result.reason == "reconnect_limit" ||
                result.reason == "authentication_failed" || result.reason == "protocol_error"))
            return tst::supervisor::pools_exhausted_exit;
        return completed ? 0 : result.reason == "cancelled" ? 130 : 3;
    } catch (const tst::stratum::ProductiveFault& e) {
        if (display) display->message("WARNING", std::string("Solver recovery requested: ") + e.what());
        else std::cerr << "solver recovery requested: " << e.what() << '\n';
        return 7;
    } catch (const SolverFault& e) {
        if (display) {
            display->message("ERROR", e.what());
            display->startup_failure(e.what(), failure_recommendation(e.what()));
        }
        else std::cerr << "solver fault: " << e.what() << '\n';
        try { std::rethrow_if_nested(e); }
        catch (const tst::cuda::Error& error) {
            if (guardian_requested_for_exit) return device_exit(error);
        } catch (...) {}
        return 4;
    } catch (const tst::cuda::Error& e) {
        if (display) {
            display->message("ERROR", cuda_error_message(e));
            display->startup_failure(cuda_error_message(e), failure_recommendation(cuda_error_message(e)));
        }
        else std::cerr << "CUDA device error: " << cuda_error_message(e) << '\n';
        return guardian_requested_for_exit ? device_exit(e) : 2;
    } catch (const std::exception& e) {
        if (display) {
            display->message("ERROR", e.what());
            display->startup_failure(e.what(), failure_recommendation(e.what()));
        }
        else std::cerr << "configuration/session error: " << e.what() << '\n';
        return 2;
    }
}
