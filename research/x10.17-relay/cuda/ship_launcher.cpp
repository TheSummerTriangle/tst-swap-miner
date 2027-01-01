// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
// Windows x64 launcher. The NVIDIA driver is loaded lazily from the trusted
// system directory only for GPU-dependent commands; help/version/configuration
// and diagnostics run without it. Mining resolves effective configuration and
// unified VRAM admission before selecting the 8G or 12G solver executable.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include "tst/coin_registry.hpp"
#include "tst/hardware_discovery.hpp"
#include "tst/launcher_dispatch.hpp"
#include "tst/device_selection.hpp"
#include "console_style.hpp"
#include "tst/memory_admission.hpp"
#include "tst/version.hpp"
#include <algorithm>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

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

std::string to_utf8(std::wstring_view text) {
    if (text.empty()) return {};
    const auto length = WideCharToMultiByte(CP_UTF8, 0, text.data(),
        static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    if (length <= 0)
        throw std::system_error(GetLastError(), std::system_category(), "converting arguments to UTF-8");
    std::string out(static_cast<std::size_t>(length), '\0');
    if (WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                            out.data(), length, nullptr, nullptr) <= 0)
        throw std::system_error(GetLastError(), std::system_category(), "converting arguments to UTF-8");
    return out;
}

std::wstring from_utf8(std::string_view text) {
    if (text.empty()) return {};
    const auto length = MultiByteToWideChar(CP_UTF8, 0, text.data(),
        static_cast<int>(text.size()), nullptr, 0);
    if (length <= 0)
        throw std::system_error(GetLastError(), std::system_category(), "converting arguments from UTF-8");
    std::wstring out(static_cast<std::size_t>(length), L'\0');
    if (MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                            out.data(), length) <= 0)
        throw std::system_error(GetLastError(), std::system_category(), "converting arguments from UTF-8");
    return out;
}

void append_argument(std::wstring& command, std::wstring_view argument) {
    if (!command.empty()) command += L' ';
    command += L'"';
    size_t slashes = 0;
    for (const auto ch : argument) {
        if (ch == L'\\') {
            ++slashes;
            continue;
        }
        command.append(ch == L'"' ? 2 * slashes + 1 : slashes, L'\\');
        command += ch;
        slashes = 0;
    }
    command.append(2 * slashes, L'\\');
    command += L'"';
}

BOOL WINAPI handle_console_event(DWORD event) {
    return event == CTRL_C_EVENT || event == CTRL_BREAK_EVENT;
}

struct EnvironmentOverride {
    std::wstring name;
    bool existed = false;
    std::wstring previous;
    EnvironmentOverride() = default;
    EnvironmentOverride(const EnvironmentOverride&) = delete;
    EnvironmentOverride& operator=(const EnvironmentOverride&) = delete;
    EnvironmentOverride(EnvironmentOverride&& other) noexcept
        : name(std::move(other.name)), existed(other.existed),
          previous(std::move(other.previous)) {
        other.name.clear();
    }
    EnvironmentOverride& operator=(EnvironmentOverride&& other) noexcept {
        if (this != &other) {
            if (!name.empty())
                SetEnvironmentVariableW(name.c_str(), existed ? previous.c_str() : nullptr);
            name = std::move(other.name);
            existed = other.existed;
            previous = std::move(other.previous);
            other.name.clear();
        }
        return *this;
    }
    ~EnvironmentOverride() {
        if (!name.empty())
            SetEnvironmentVariableW(name.c_str(), existed ? previous.c_str() : nullptr);
    }
};

EnvironmentOverride apply_environment(const std::wstring& name, const std::wstring& value) {
    EnvironmentOverride restore;
    restore.name = name;
    const DWORD needed = GetEnvironmentVariableW(name.c_str(), nullptr, 0);
    if (needed > 0) {
        restore.existed = true;
        restore.previous.resize(needed);
        GetEnvironmentVariableW(name.c_str(), restore.previous.data(), needed);
        restore.previous.resize(needed > 0 ? needed - 1 : 0);
    } else if (GetLastError() != ERROR_ENVVAR_NOT_FOUND) {
        throw std::system_error(GetLastError(), std::system_category(),
                                "reading child environment");
    }
    if (!SetEnvironmentVariableW(name.c_str(), value.c_str()))
        throw std::system_error(GetLastError(), std::system_category(),
                                "setting child environment");
    return restore;
}

int launch(const std::filesystem::path& exe, const std::vector<std::string>& args,
           const std::vector<std::pair<std::wstring, std::wstring>>& environment = {}) {
    if (!std::filesystem::exists(exe))
        throw std::runtime_error("required component is missing from the package: " + exe.filename().string());
    std::wstring command;
    append_argument(command, exe.native());
    for (const auto& arg : args) append_argument(command, from_utf8(arg));
    std::vector<EnvironmentOverride> restores;
    restores.reserve(environment.size());
    for (const auto& [name, value] : environment)
        restores.push_back(apply_environment(name, value));
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION child{};
    SetConsoleCtrlHandler(handle_console_event, TRUE);
    if (!CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, TRUE, 0, nullptr,
                        nullptr, &startup, &child))
        throw std::system_error(GetLastError(), std::system_category(), "starting the miner");
    CloseHandle(child.hThread);
    const auto waited = WaitForSingleObject(child.hProcess, INFINITE);
    DWORD status = 1;
    if (waited == WAIT_OBJECT_0) GetExitCodeProcess(child.hProcess, &status);
    CloseHandle(child.hProcess);
    return static_cast<int>(status);
}

std::filesystem::path executable_directory() {
    std::wstring module(32768, L'\0');
    const auto length = GetModuleFileNameW(nullptr, module.data(), static_cast<DWORD>(module.size()));
    if (!length || length == module.size())
        throw std::runtime_error("cannot locate the launcher directory");
    module.resize(length);
    return std::filesystem::path(module).parent_path();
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
        "  tst-swap-miner.exe --run --pool HOST:PORT --login WALLET [--pass WORKER]\n"
        "                [--mem-mode auto|12g|8g] [--duration-ms N] [--shares N] [--max-graphs N]\n"
        "  tst-swap-miner.exe --run --config PATH [--profile NAME]\n"
        "  tst-swap-miner.exe --selftest [--json] [--mem-mode auto|12g|8g]\n\n"
        "Configuration (no mining, no GPU required):\n"
        "  tst-swap-miner.exe --validate-config PATH [--profile NAME]\n"
        "  tst-swap-miner.exe --generate-config PATH [--force] [--profile NAME]\n"
        "  tst-swap-miner.exe --list-profiles [--config PATH]\n"
        "  tst-swap-miner.exe --list-devices\n"
        "  tst-swap-miner.exe --setup                     interactive first-time wizard\n"
        "  tst-swap-miner.exe --diagnostics [--diagnostics-export PATH]\n"
        "  tst-swap-miner.exe --check-advanced-thermal    optional Aurel library/capability report\n"
        "  tst-swap-miner.exe --install-advanced-thermal  explicit Linux lightweight private install (Windows uses System32 only)\n"
        "  tst-swap-miner.exe --install-advanced-thermal --advanced-thermal-run-fallback\n"
        "                                            explicit large .run fallback consent (Linux)\n"
        "  tst-swap-miner.exe --remove-advanced-thermal   remove private installation (no system changes)\n\n"
        "Observatory: --advanced-thermal enables optional display-only thermal telemetry.\n"
        "Console: H G E S N T ?  panels; A J V C  toggles; P R pause/resume; Q quit.\n"
        "Runtime: an official NVIDIA R580+ driver with CUDA 13.x driver API (13000+).\n"
        "Native sm_86/sm_89/sm_120 cubins use CUDA 13.x minor-version compatibility; other >=8.6 PTX fallback requires API 13050+.\n"
        "Compatibility and physical qualification are reported separately; see docs/DRIVER-COMPATIBILITY.md.\n"
        "No CUDA toolkit, local node, coordinator, lease or TST research service is required.\n"
        "Memory admission: reserve 512 MiB; 12G needs 9216 MiB usable VRAM; 8G needs 7168 MiB.\n";
}

void print_version() {
    std::cout << program_name << " " << version_string << "\n"
                 "TST Swap Miner | Mocha console | SCH1-64K | CUDA | zero developer fees\n";
}
} // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc > 0) set_program_name(to_utf8(argv[0]));
    tst::console::style::enable_console_utf8();
    try {
        std::vector<std::string> tokens;
        tokens.reserve(argc > 1 ? static_cast<std::size_t>(argc - 1) : 0);
        for (int i = 1; i < argc; ++i) tokens.push_back(to_utf8(argv[i]));
        const auto parsed = tst::launcher::parse_arguments(tokens);
        if (parsed.output_option != "json")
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
            const auto cli = directory / L"tst-cli.exe";
            const auto fallback = directory / L"tst-session.exe";
            const auto& tool = std::filesystem::exists(cli) ? cli : fallback;
            if (!std::filesystem::exists(tool))
                throw std::runtime_error(
                    "configuration commands require the packaged CPU CLI (tst-cli.exe); "
                    "extract the complete release package or rebuild it");
            return launch(tool, parsed.forwarded_base);
        }
        if (parsed.action == tst::launcher::Action::list_devices) {
            list_devices();
            return 0;
        }

        const bool console = [] {
            DWORD mode = 0;
            return GetConsoleMode(GetStdHandle(STD_OUTPUT_HANDLE), &mode) &&
                   GetConsoleMode(GetStdHandle(STD_ERROR_HANDLE), &mode);
        }();
        tst::launcher::ConfigurationResolution resolution;
        if (parsed.target == tst::launcher::Target::mining) {
            resolution = tst::launcher::resolve_configuration(parsed, console, console);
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
            if (!(console && (parsed.target != tst::launcher::Target::mining || resolution.human))) {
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
            std::string resolved;
            for (const auto& device : plan.devices) {
                if (!resolved.empty()) resolved += ',';
                resolved += device.gpu->uuid;
                resolved += device.compact ? ":8g" : ":12g";
            }
            const std::vector<std::pair<std::wstring, std::wstring>> environment{
                {L"TST_CONSTELLATION_DEVICES", from_utf8(resolved)}
            };
            const wchar_t* solver = plan.needs_compact_binary ? L"tst-miner-8g.exe" : L"tst-miner-12g.exe";
            return launch(directory / solver, args, environment);
#else
            const auto solver = directory / (plan.needs_compact_binary ? "tst-miner-8g" : "tst-miner-12g");
            return launch(solver, args);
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
        if (!(console && (parsed.target != tst::launcher::Target::mining || resolution.human))) {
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
        const wchar_t* solver = mem8 ? L"tst-miner-8g.exe" : L"tst-miner-12g.exe";
        return launch(directory / solver, args);
    } catch (const std::exception& error) {
        std::cerr << program_name << ": " << error.what() << '\n';
        return 2;
    }
}
