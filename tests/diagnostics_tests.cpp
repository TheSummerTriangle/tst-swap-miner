// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
#include "diagnostics.hpp"
#include "sha256.hpp"
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#ifndef _WIN32
#include <dlfcn.h>
#endif

namespace {
int checks = 0;
void check(bool ok, const char* why) {
    ++checks;
    if (!ok) throw std::runtime_error(why);
}
std::filesystem::path scratch() {
    return std::filesystem::temp_directory_path() /
        ("tst-diagnostics-tests-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
}
void write(const std::filesystem::path& path, std::string_view text) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream file(path, std::ios::binary);
    file << text;
    if (!file) throw std::runtime_error("write failed");
}
std::size_t visible(std::string_view line) {
    std::size_t width = 0;
    for (std::size_t i = 0; i < line.size();) {
        if (static_cast<unsigned char>(line[i]) == 0x1b) {
            const auto end = line.find('m', i);
            if (end == std::string_view::npos) break;
            i = end + 1;
            continue;
        }
        if ((static_cast<unsigned char>(line[i]) & 0xC0) != 0x80) ++width;
        ++i;
    }
    return width;
}
void check_width(const std::string& rendered, unsigned width) {
    std::size_t start = 0;
    while (start <= rendered.size()) {
        const auto end = rendered.find('\n', start);
        const auto line = rendered.substr(start, end == std::string::npos ? std::string::npos : end - start);
        if (visible(line) > width) { std::cerr << "WIDTH " << width << " LINE " << visible(line) << " " << line << "\n"; }
        check(visible(line) <= width, "diagnostic line wider than terminal");
        if (end == std::string::npos) break;
        start = end + 1;
    }
}
void set_env(const char* name, const std::string& value) {
#ifdef _WIN32
    _putenv_s(name, value.c_str());
#else
    setenv(name, value.c_str(), 1);
#endif
}
std::string collapse_whitespace(std::string_view text) {
    std::string out;
    bool space = false;
    for (const char ch : text) {
        if (ch == '\n' || ch == '\r' || ch == '\t' || ch == ' ') {
            space = true;
            continue;
        }
        if (space && !out.empty()) out += ' ';
        space = false;
        out += ch;
    }
    return out;
}
#ifndef _WIN32
int fan_diagnostics_scenario(const char* library_path) {
    using namespace tst::crypto;
    void* handle = dlopen(library_path, RTLD_NOW | RTLD_LOCAL);
    check(handle != nullptr, "fake NVML dlopen failed for diagnostics");
    auto symbol = [&](const char* name) -> void* {
        void* value = dlsym(handle, name);
        check(value != nullptr, "fake fan control symbol missing");
        return value;
    };
    auto reset = reinterpret_cast<void (*)()>(symbol("tst_fake_nvml_reset"));
    auto set_num_fans_supported = reinterpret_cast<void (*)(int)>(symbol("tst_fake_nvml_set_num_fans_supported"));
    auto set_fan_v2_supported = reinterpret_cast<void (*)(int)>(symbol("tst_fake_nvml_set_fan_v2_supported"));
    auto set_fan_rpm_supported = reinterpret_cast<void (*)(int)>(symbol("tst_fake_nvml_set_fan_rpm_supported"));
    auto set_fan_target_supported = reinterpret_cast<void (*)(int)>(symbol("tst_fake_nvml_set_fan_target_supported"));
    auto set_fan_policy_supported = reinterpret_cast<void (*)(int)>(symbol("tst_fake_nvml_set_fan_policy_supported"));
    auto set_fan_speed_supported = reinterpret_cast<void (*)(int)>(symbol("tst_fake_nvml_set_fan_speed_supported"));
    auto set_fan_speed_error = reinterpret_cast<void (*)(int)>(symbol("tst_fake_nvml_set_fan_speed_error"));
    set_env("TST_NVML_LIBRARY", library_path);
    set_env("TST_CUDA_DRIVER_LIB", "/nonexistent/libcuda.so.1");

    auto normalize = [](std::string text) {
        std::string out;
        bool space = false;
        for (const char ch : text) {
            if (ch == '\n' || ch == '\r' || ch == '\t' || ch == ' ') {
                space = true;
                continue;
            }
            if (space && !out.empty()) out += ' ';
            space = false;
            out += ch;
        }
        return out;
    };
    auto render = [&] {
        const auto report = tst::diagnostics::collect({}, "");
        return std::make_pair(normalize(tst::diagnostics::render_human(report, 80, false, false)),
                              normalize(tst::diagnostics::to_json(report)));
    };

    reset();
    auto [supported, supported_json] = render();
    check(supported.find("GPU 0 fan telemetry") != std::string::npos &&
          supported.find("Supported (intended-speed readings; read-only)") != std::string::npos &&
          supported.find("board percentage yes") != std::string::npos &&
          supported.find("fans 2") != std::string::npos &&
          supported.find("individual percentage yes") != std::string::npos &&
          supported.find("RPM yes") != std::string::npos &&
          supported.find("target yes") != std::string::npos &&
          supported.find("policy yes") != std::string::npos,
          "diagnostics supported fan capability coverage");
    check(supported_json.find("GPU 0 fan telemetry") != std::string::npos &&
          supported_json.find("Supported (intended-speed readings; read-only)") != std::string::npos,
          "diagnostics export carries fan capability");

    reset();
    set_num_fans_supported(0);
    set_fan_v2_supported(0);
    set_fan_rpm_supported(0);
    set_fan_target_supported(0);
    set_fan_policy_supported(0);
    const auto board_only = render().first;
    check(board_only.find("Board fan percentage only") != std::string::npos &&
          board_only.find("board percentage yes") != std::string::npos &&
          board_only.find("individual percentage no") != std::string::npos,
          "diagnostics board-percentage-only distinction");

    reset();
    set_fan_speed_supported(0);
    set_num_fans_supported(0);
    const auto unsupported = render().first;
    check(unsupported.find("Unsupported (device reports no fan telemetry)") != std::string::npos &&
          unsupported.find("board percentage no") != std::string::npos,
          "diagnostics unsupported fan distinction");

    reset();
    set_fan_speed_error(10); // NVML_ERROR_TIMEOUT
    set_num_fans_supported(0);
    const auto temporary = render().first;
    check(temporary.find("Temporarily unavailable (retry later)") != std::string::npos,
          "diagnostics temporarily unavailable fan distinction");

    dlclose(handle);
    std::cout << "PASS: fan diagnostics capability and availability assertions\n";
    return 0;
}
#endif

} // namespace

int main(int argc, char** argv) {
    try {
#ifndef _WIN32
        if (argc >= 3 && std::string_view(argv[1]) == "--fan")
            return fan_diagnostics_scenario(argv[2]);
#else
        (void)argc; (void)argv;
#endif
        using namespace tst::crypto;
        check(Sha256{}.finish_hex() ==
              "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855",
              "SHA-256 empty vector");
        Sha256 abc;
        abc.update("abc");
        check(abc.finish_hex() == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
              "SHA-256 abc vector");
        Sha256 split;
        split.update("a");
        split.update("b");
        split.update("c");
        check(split.finish_hex() == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
              "SHA-256 incremental vector");

        const auto base = scratch();
        const auto file = base / "payload.txt";
        write(file, "abc");
        std::string hash_error;
        check(file_sha256(file, hash_error) ==
              "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
              "file SHA-256 mismatch");

        const auto config_dir = base / "config" / "tst-miner";
        write(config_dir / "config.json", R"({
          "schema_version": 1,
          "default_profile": "private",
          "defaults": {
            "pool": {"endpoints": ["secret-pool.private.example:3333"],
                     "login": "SECRETWALLET123", "password": "secretworker"},
            "observatory": {"monitor_port": 9410},
            "statistics": {"persist": true, "path": "/home/person/private/stats.json"},
            "guardian": {"directory": "/home/person/private/guardian", "pci": "0000:01:00.0",
                         "core_c": 0, "hotspot_c": 95, "memory_c": 95}
          },
          "profiles": {"private": {}}
        })");
        set_env("HOME", (base / "home").string());
#ifdef _WIN32
        set_env("APPDATA", (base / "config").string());
        set_env("LOCALAPPDATA", (base / "state").string());
        set_env("CUDA_CACHE_DISABLE", "1");
#else
        set_env("XDG_CONFIG_HOME", (base / "config").string());
        set_env("XDG_STATE_HOME", (base / "state").string());
#endif
        set_env("TST_CUDA_DRIVER_LIB", "/nonexistent/libcuda.so.1");

#ifndef _WIN32
        set_env("TST_NVML_LIBRARY", "/nonexistent/libnvidia-ml.so.1");
#endif
        const auto report = tst::diagnostics::collect({}, "");
#ifdef _WIN32
        // Trusted System32 CUDA loading is intentional; the POSIX environment
        // override cannot mask a driver that is present on the qualification host.
        check(report.platform == "Windows x64", "Windows diagnostics platform mismatch");
#else
        check(!report.driver_available, "driverless diagnostics claimed a driver");
        check(report.has_error, "configured thermal limits with no NVML must be diagnosed as incompatible");
#endif
        const auto human = tst::diagnostics::render_human(report, 60, false, false);
        const auto json = tst::diagnostics::to_json(report);
        for (const auto& text : {human, json}) {
            check(text.find("SECRETWALLET123") == std::string::npos, "wallet leaked");
            check(text.find("secretworker") == std::string::npos, "credential leaked");
            check(text.find("secret-pool.private.example") == std::string::npos, "endpoint leaked");
            check(text.find("/home/person") == std::string::npos, "personal path leaked");
            check(text.find("0000:01:00.0") == std::string::npos, "GPU PCI/UUID leaked");
        }
        check(report.redactions.size() >= 2, "redaction policy not declared");
        check(human.find("Advanced thermal telemetry") != std::string::npos &&
              human.find("Disabled (optional") != std::string::npos &&
              human.find("--advanced-thermal") != std::string::npos,
              "diagnostics reports advanced thermal disabled by default");
        const auto human_normalized = collapse_whitespace(human);
        check(human_normalized.find("Driver qualification") != std::string::npos &&
              (human_normalized.find("compatible; physical GPU/driver pairing qualification is separate") != std::string::npos ||
               human_normalized.find("unsupported") != std::string::npos),
              "diagnostics distinguishes compatible/unqualified from unsupported driver states");
        for (const unsigned width : {40u, 60u, 80u}) {
            check_width(tst::diagnostics::render_human(report, width, true, true), width);
            check_width(tst::diagnostics::render_human(report, width, false, false), width);
        }

#ifndef _WIN32
        const auto advanced_config = base / "advanced.json";
        write(advanced_config, R"({
          "schema_version": 1,
          "default_profile": "default",
          "defaults": {"observatory": {"advanced_thermal": true}},
          "profiles": {"default": {}}
        })");
        const auto missing_library = base / "private" / "libnvidia-api.so.1";
        set_env("TST_NVAPI_LIBRARY", missing_library.string());
        const auto advanced_report = tst::diagnostics::collect(advanced_config, "");
        const auto advanced_human = tst::diagnostics::render_human(advanced_report, 60, false, false);
        const auto advanced_json = tst::diagnostics::to_json(advanced_report);
        check(advanced_human.find("Advanced thermal telemetry") != std::string::npos &&
              advanced_human.find("Unavailable (thermal library missing)") != std::string::npos &&
              advanced_human.find("Not available") != std::string::npos &&
              advanced_human.find("Mining unaffected") != std::string::npos,
              "diagnostics advanced thermal missing-library state");
        check(advanced_human.find(missing_library.string()) == std::string::npos &&
              advanced_json.find(missing_library.string()) == std::string::npos,
              "diagnostics advanced thermal leaked explicit library path");
        unsetenv("TST_NVAPI_LIBRARY");
#endif
        auto synthetic = report;
        synthetic.groups.push_back({"Hardware", {{"GPU 0", "RTX 3080 · sm_86 (Ampere) · 12288 MiB", "ok"}}});
        synthetic.recommendations = {"Install or update the official NVIDIA driver."};
        const auto colored = tst::diagnostics::render_human(synthetic, 60, true, true);
        check(colored.find("\033[38;2;") != std::string::npos, "diagnostics lost Catppuccin color");

        std::filesystem::remove_all(base);
        std::cout << "PASS: " << checks << " diagnostics redaction, rendering and SHA-256 assertions\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << "\n";
        return 1;
    }
}
