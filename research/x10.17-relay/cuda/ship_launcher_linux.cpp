// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
// Linux launcher for the SCH1-64K release. The CUDA driver is loaded lazily
// only for GPU-dependent commands. Help, version, configuration and diagnostic
// commands run without a driver; mining resolves effective configuration and
// unified VRAM admission before selecting the 8G or 12G solver executable.
#include <array>
#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>
#include "tst/coin_registry.hpp"
#include "tst/hardware_discovery.hpp"
#include "tst/launcher_dispatch.hpp"
#include "tst/device_selection.hpp"
#include "tst/memory_admission.hpp"
#include "tst/version.hpp"
#include "console_style.hpp"

namespace {
using namespace std::literals;

constexpr std::string_view version_string = tst::version;

// The package ships this launcher as tst-swap-miner and, for existing scripts, as tst-miner.
// Identity output follows the name it was started under, so both keep their historical output.
std::string program_name = "tst-swap-miner";
void set_program_name(std::string_view invoked) {
    const auto slash = invoked.find_last_of("/\\");
    if (slash != std::string_view::npos) invoked.remove_prefix(slash + 1);
    if (invoked == "tst-miner" || invoked == "tst-miner.exe") program_name = "tst-miner";
}

int wait_for_child(pid_t child) {
    int status = 0;
    while (waitpid(child, &status, 0) < 0) {
        if (errno != EINTR) throw std::system_error(errno, std::generic_category(), "waiting for the child");
    }
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    if (WIFSIGNALED(status)) return 128 + WTERMSIG(status);
    return 1;
}

volatile sig_atomic_t child_pid = 0;
void forward_signal(int signal) {
    if (child_pid > 0) kill(static_cast<pid_t>(child_pid), signal);
}

int launch(const std::filesystem::path& exe, const std::vector<std::string>& args,
           const std::vector<std::pair<std::string, std::string>>& environment = {}) {
    if (!std::filesystem::exists(exe))
        throw std::runtime_error("required component is missing from the package: " + exe.filename().string());
    const auto exe_text = exe.string();
    std::vector<char*> argv;
    argv.reserve(args.size() + 2);
    argv.push_back(const_cast<char*>(exe_text.c_str()));
    for (const auto& arg : args) argv.push_back(const_cast<char*>(arg.c_str()));
    argv.push_back(nullptr);

    struct sigaction action {};
    action.sa_handler = forward_signal;
    sigemptyset(&action.sa_mask);
    for (int signal : {SIGINT, SIGTERM, SIGHUP}) sigaction(signal, &action, nullptr);

    const pid_t child = fork();
    if (child < 0) throw std::system_error(errno, std::generic_category(), "fork");
    if (child == 0) {
        for (int sig : {SIGINT, SIGTERM, SIGHUP}) signal(sig, SIG_DFL);
        for (const auto& [key, value] : environment)
            ::setenv(key.c_str(), value.c_str(), 1);
        execv(exe.c_str(), argv.data());
        std::fprintf(stderr, "%s: cannot start %s: %s\n", program_name.c_str(), exe.c_str(), std::strerror(errno));
        _exit(127);
    }
    child_pid = child;
    return wait_for_child(child);
}

std::filesystem::path executable_directory() {
    std::array<char, 4096> module{};
    const auto length = readlink("/proc/self/exe", module.data(), module.size() - 1);
    if (length <= 0 || static_cast<size_t>(length) >= module.size() - 1)
        throw std::runtime_error("cannot locate the launcher directory");
    module[length] = '\0';
    return std::filesystem::path(module.data()).parent_path();
}

void list_devices() {
    const auto probe = tst::hardware::probe();
    if (!probe.driver_available || probe.status != tst::hardware::ProbeStatus::ready) {
        throw std::runtime_error(probe.detail.empty()
            ? "NVIDIA CUDA driver library is not ready" : probe.detail);
    }
    std::cout << tst::hardware::render_device_list(probe);
}

void print_help() {
    std::cout <<
        "TST Swap Miner " << version_string << " - Swap (XWP), Cuckaroo29s\n"
        "Zero developer fee. No account, telemetry or external service is required.\n\n"
        "Mining:\n"
        "  tst-swap-miner --run --pool HOST:PORT --login WALLET [--pass WORKER]\n"
        "            [--mem-mode auto|12g|8g] [--duration-ms N] [--shares N] [--max-graphs N]\n"
        "  tst-swap-miner --run --config PATH [--profile NAME]\n"
        "  tst-swap-miner --selftest [--json] [--mem-mode auto|12g|8g]\n"
        "  tst-swap-miner FIRST_NONCE GRAPH_COUNT\n\n"
        "Configuration (no mining, no GPU required):\n"
        "  tst-swap-miner --validate-config PATH [--profile NAME]\n"
        "  tst-swap-miner --generate-config PATH [--force] [--profile NAME]\n"
        "  tst-swap-miner --list-profiles [--config PATH]\n"
        "  tst-swap-miner --list-devices\n"
        "  tst-swap-miner --setup                      interactive first-time wizard\n"
        "  tst-swap-miner --diagnostics [--diagnostics-export PATH]\n"
        "  tst-swap-miner --check-advanced-thermal     optional Aurel library/capability report\n"
        "  tst-swap-miner --install-advanced-thermal   explicit Linux private install (official lightweight NVIDIA package)\n"
        "  tst-swap-miner --install-advanced-thermal --advanced-thermal-run-fallback\n"
        "                                         explicit consent for larger official .run fallback\n"
        "  tst-swap-miner --remove-advanced-thermal    remove private installation (no system changes)\n\n"
        "Console:\n"
        "  --output auto|human|json     machine-readable JSON is preserved\n"
        "  --color auto|always|never    --unicode auto|always|never\n"
        "  H G E S N T ?  panels        A J V C  notification/display toggles\n"
        "  P R            pause/resume  Q        graceful stop\n\n"
        "Observatory / protection:\n"
        "  --monitor-port PORT          loopback dashboard and read-only API\n"
        "  --persist-stats              bounded local statistics\n"
        "  --advanced-thermal           optional display-only thermal telemetry\n"
        "  --guardian-dir PATH          opt-in thermal/watchdog protection\n\n"
        "Runtime: an official NVIDIA R580+ driver with CUDA 13.x driver API (13000+).\n"
        "Native sm_86/sm_89/sm_120 cubins use CUDA 13.x minor-version compatibility; other >=8.6 PTX fallback requires API 13050+.\n"
        "Compatibility and physical qualification are reported separately; see docs/DRIVER-COMPATIBILITY.md.\n"
        "No CUDA toolkit, local node, coordinator, lease or TST research service is required.\n"
        "Memory admission: reserve 512 MiB; 12G needs 9216 MiB usable VRAM; 8G needs 7168 MiB.\n"
        "Live mining continues until Ctrl+C/SIGTERM unless a session limit is set.\n";
}

void print_version() {
    std::cout << program_name << " " << version_string << "\n"
                 "TST Swap Miner | Mocha console | SCH1-64K | CUDA | zero developer fees\n";
}
} // namespace

int main(int argc, char** argv) {
    if (argc > 0) set_program_name(argv[0]);
    try {
        std::vector<std::string> tokens;
        tokens.reserve(argc > 1 ? static_cast<std::size_t>(argc - 1) : 0);
        for (int i = 1; i < argc; ++i) tokens.emplace_back(argv[i]);
        const auto parsed = tst::launcher::parse_arguments(tokens);
        if (parsed.output_option != "json" && (isatty(STDOUT_FILENO) || isatty(STDERR_FILENO)))
            tst::console::style::set_terminal_title(tst::product);
        if (parsed.action == tst::launcher::Action::help) {
            print_help();
            return 0;
        }
        if (parsed.action == tst::launcher::Action::version) {
            print_version();
            return 0;
        }
        const auto directory = executable_directory();
        if (parsed.action == tst::launcher::Action::route_control) {
            const auto cli = directory / "tst-cli";
            const auto fallback = directory / "tst-session";
            const auto& tool = std::filesystem::exists(cli) ? cli : fallback;
            if (!std::filesystem::exists(tool))
                throw std::runtime_error(
                    "configuration commands require the packaged CPU CLI (tst-cli); "
                    "extract the complete release package or rebuild it");
            return launch(tool, parsed.forwarded_base);
        }
        if (parsed.action == tst::launcher::Action::list_devices) {
            list_devices();
            return 0;
        }

        bool human = isatty(STDOUT_FILENO) && isatty(STDERR_FILENO);
        tst::launcher::ConfigurationResolution resolution;
        if (parsed.target == tst::launcher::Target::mining) {
            resolution = tst::launcher::resolve_configuration(parsed, human, human);
            human = resolution.human;
        } else {
            resolution.requested = parsed.has_mem_mode
                ? tst::memory::parse_layout(parsed.mem_mode)
                : tst::memory::LayoutPreference::auto_select;
        }

        const auto probe = tst::hardware::probe();
        if (!probe.driver_available || probe.status != tst::hardware::ProbeStatus::ready)
            throw std::runtime_error(probe.detail.empty()
                ? "NVIDIA CUDA driver library is not ready" : probe.detail);
        if (probe.gpus.empty())
            throw std::runtime_error("no NVIDIA CUDA device detected: " + probe.detail);
        if (resolution.constellation) {
            tst::deviceselect::Plan plan;
            std::string error;
            if (!tst::deviceselect::plan_selection(probe, resolution.settings, std::string(tst::memory::layout_name(resolution.requested)), plan, error))
                throw std::runtime_error(error);
            if (!probe.api_version_measured)
                throw std::runtime_error("CUDA driver API version could not be measured; install or update an official NVIDIA R580+ driver with CUDA 13.x driver API support");
            if (!tst::hardware::driver_api_version_supported(probe))
                throw std::runtime_error("unsupported CUDA driver: " +
                    tst::hardware::driver_api_compatibility_text(probe) + "; install or update an official NVIDIA R580+ driver");
            if (!(human)) {
            std::cerr << "launcher constellation=on devices=" << plan.devices.size()
                      << " binary=" << (plan.needs_compact_binary ? "8g" : "12g");
            if (!tst::hardware::driver_api_version_release_baseline(probe))
                std::cerr << " driver-warning=compatibility-only";
            for (const auto& device : plan.devices) {
                if (tst::hardware::classify_architecture(
                        device.gpu->compute_major, device.gpu->compute_minor) ==
                    tst::hardware::ArchitectureCompatibility::ptx_fallback)
                    std::cerr << " ptx-warning=gpu" << device.ordinal;
            }
            std::cerr << '\n';
            } else {
                if (!tst::hardware::driver_api_version_release_baseline(probe))
                    std::cerr << "launcher warning=driver compatibility-only\n";
                for (const auto& device : plan.devices)
                    if (tst::hardware::classify_architecture(device.gpu->compute_major, device.gpu->compute_minor) ==
                        tst::hardware::ArchitectureCompatibility::ptx_fallback)
                        std::cerr << "launcher warning=PTX fallback for GPU " << device.ordinal << '\n';
            }
            const auto args = tst::launcher::forwarded_for_launch(
                parsed, resolution.requested,
                parsed.target != tst::launcher::Target::direct,
                parsed.target == tst::launcher::Target::mining);
#ifdef _WIN32
            const wchar_t* solver = plan.needs_compact_binary ? L"tst-miner-8g.exe" : L"tst-miner-12g.exe";
            return launch(directory / solver, args);
#else
            std::string resolved;
            for (const auto& device : plan.devices) {
                if (!resolved.empty()) resolved += ',';
                resolved += device.gpu->uuid;
                resolved += device.compact ? ":8g" : ":12g";
            }
            const std::vector<std::pair<std::string, std::string>> environment{
                {"TST_CONSTELLATION_DEVICES", resolved}
            };
            const auto solver = directory / (plan.needs_compact_binary ? "tst-miner-8g" : "tst-miner-12g");
            return launch(solver, args, environment);
#endif
        }
        const auto* gpu = tst::hardware::primary_gpu(probe);
        if (!gpu) {
            std::string detail = "GPU 0 could not be discovered";
            for (const auto& warning : probe.warnings) detail += "; " + warning;
            throw std::runtime_error(detail);
        }
        if (const auto admission = tst::hardware::launch_admission_error(probe, *gpu);
            !admission.empty())
            throw std::runtime_error(admission);
        const auto architecture = tst::hardware::classify_architecture(
            gpu->compute_major, gpu->compute_minor);
        const auto cap = tst::hardware::vram_cap_mib();
        const auto& plan = tst::default_coin.algo.memory;
        const auto budget = tst::hardware::budget_for(*gpu, plan, cap);
        if (budget.malformed)
            throw std::runtime_error("GPU memory budget is malformed (free VRAM exceeds total VRAM or invalid operator cap)");
        if (!gpu->total_memory_measured || !gpu->free_memory_measured) {
            std::string detail = "GPU VRAM could not be measured";
            for (const auto& warning : gpu->warnings) detail += "; " + warning;
            for (const auto& warning : probe.warnings) detail += "; " + warning;
            throw std::runtime_error(detail);
        }
        const auto decision = tst::memory::admit(plan, resolution.requested, budget);
        if (!decision.admitted) {
            if (!budget.usable_mib)
                throw std::runtime_error("GPU usable VRAM could not be measured");
            throw std::runtime_error("need " + std::to_string(decision.required_mib) +
                " MiB usable VRAM, have " + std::to_string(*budget.usable_mib) + " MiB");
        }
        const bool mem8 = decision.selected == tst::memory::LayoutPreference::layout_8g;
        if (architecture == tst::hardware::ArchitectureCompatibility::ptx_fallback)
            std::cerr << "launcher warning=PTX fallback for " << tst::hardware::architecture_name(
                gpu->compute_major, gpu->compute_minor) << "; this target is unqualified; " <<
                tst::hardware::architecture_driver_compatibility_text(
                    probe, gpu->compute_major, gpu->compute_minor) << '\n';
        if (!tst::hardware::driver_api_version_release_baseline(probe))
            std::cerr << "launcher warning=" <<
                tst::hardware::driver_api_qualification_text(probe) << '\n';
        if (!human) {
            std::cerr << "launcher mem-mode=" << (mem8 ? "8g" : "12g")
                      << " total_mib=" << (budget.total_mib ? std::to_string(*budget.total_mib) : "unknown")
                      << " free_mib=" << (budget.free_mib ? std::to_string(*budget.free_mib) : "unknown")
                      << " reserve_mib=" << budget.reserve_mib
                      << " usable_mib=" << (budget.usable_mib ? std::to_string(*budget.usable_mib) : "unknown")
                      << " engine=" << (architecture == tst::hardware::ArchitectureCompatibility::native_compiled
                              ? "native" : "ptx-fallback");
            if (budget.cap_mib) std::cerr << " cap_mib=" << *budget.cap_mib;
            std::cerr << '\n';
        }
        const auto args = tst::launcher::forwarded_for_launch(
            parsed, decision.selected,
            parsed.target != tst::launcher::Target::direct,
            parsed.target == tst::launcher::Target::mining);
        const auto solver = directory / (mem8 ? "tst-miner-8g" : "tst-miner-12g");
        return launch(solver, args);
    } catch (const std::exception& error) {
        std::cerr << program_name << ": " << error.what() << '\n';
        return 2;
    }
}
