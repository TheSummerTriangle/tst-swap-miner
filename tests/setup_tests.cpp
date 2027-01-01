// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
#include "setup_wizard.hpp"
#include "aurel_installer.hpp"
#include "hardware.hpp"
#include "tst/config.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <tuple>
#include <utility>

namespace {
int checks = 0;
void check(bool ok, const char* why) {
    ++checks;
    if (!ok) throw std::runtime_error(why);
}
std::filesystem::path scratch() {
    return std::filesystem::temp_directory_path() /
        ("tst-setup-tests-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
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
        check(visible(line) <= width, "rendered line wider than terminal");
        if (end == std::string::npos) break;
        start = end + 1;
    }
}
bool has_color(const std::string& text) { return text.find("\033[38;2;") != std::string::npos; }
bool high_bytes(const std::string& text) {
    for (const unsigned char c : text) if (c >= 128) return true;
    return false;
}
} // namespace


void layout_recommendation() {
    tst::hardware::Probe absent;
    check(tst::hardware::memory_layout_recommendation(absent) == "auto",
          "missing driver did not recommend auto layout");
    tst::hardware::Probe probe;
    probe.driver_available = true;
    probe.status = tst::hardware::ProbeStatus::ready;
    tst::hardware::Gpu gpu;
    gpu.total_memory_measured = true;
    gpu.free_memory_measured = true;
    probe.gpus.push_back(gpu);
    for (const auto [mib, free_mib, expected] : std::array<std::tuple<std::uint64_t, std::uint64_t, std::string_view>, 6>{
             std::tuple<std::uint64_t, std::uint64_t, std::string_view>{8192, 8192, "8g"},
             {10240, 9216, "12g"}, {10240, 9215, "8g"},
             {12288, 12288, "12g"}, {16384, 16384, "12g"},
             {6144, 6144, "insufficient"}}) {
        probe.gpus.front().total_memory_bytes = mib << 20;
        probe.gpus.front().free_memory_bytes = free_mib << 20;
        check(tst::hardware::memory_layout_recommendation(probe) == expected,
              "shared layout recommendation diverged from usable-VRAM policy");
    }
    probe.gpus.front().total_memory_bytes = 12288ULL << 20;
    probe.gpus.front().free_memory_measured = false;
    probe.gpus.front().free_memory_bytes = 0;
    check(tst::hardware::memory_layout_recommendation(probe) == "auto",
          "unknown free memory did not prefer auto recommendation");
}

void thermal_install_feedback() {
    using namespace tst::wizard;
    tst::aurel::installer::Context context;
    context.linux_supported = true;
    context.driver_version = "595.99.02";
    context.architecture = "x86_64";
    tst::aurel::installer::Status status;
    check(!thermal_install_available(context, status), "driverless install should be unavailable");
    context.driver_available = true;
    context.gpu_available = true;
    context.driver_stack = "conventional_nvidia";
    check(thermal_install_available(context, status), "supported Linux installation should be offered");
    context.linux_supported = false;
    check(!thermal_install_available(context, status), "Windows must not offer private installation");
    context.linux_supported = true;
    context.driver_stack = "community_nvdriver";
    check(!thermal_install_available(context, status), "community driver must not offer installation");
    context.driver_stack = "conventional_nvidia";
    status.system_library_available = true;
    check(!thermal_install_available(context, status), "existing system library must not trigger a download");
    status.system_library_available = false;
    status.private_verified = true;
    check(!thermal_install_available(context, status), "verified private library must not trigger a download");
    status.private_verified = false;
    const auto lookup = render_screen(thermal_lookup_consent_screen(), 120, false, false);
    check(lookup.find("downloads package information") != std::string::npos &&
          lookup.find("separate consent") != std::string::npos && lookup.find("n: skip") != std::string::npos,
          "metadata download must request explicit consent before resolution");
    status.package_status = "unavailable";
    for (const std::string reason : {"download_dns_failed", "download_proxy_invalid",
                                    "download_proxy_authentication_failed"}) {
        status.package_status_reason = reason;
        status.package_status_detail = "Check DNS and HTTPS proxy settings.";
        const auto screen = thermal_install_consent_screen(context, status);
        std::string text;
        for (const auto& line : screen.body) text += line + "\n";
        check(text.find(reason) != std::string::npos &&
              text.find(status.package_status_detail) != std::string::npos &&
              text.find("authenticated offline option") != std::string::npos &&
              text.find("SHA-256") != std::string::npos &&
              text.find("chmod go-w PATH") != std::string::npos &&
              text.find("--advanced-thermal-package PATH --advanced-thermal-sha256 HEX") != std::string::npos &&
              text.find("retry online") != std::string::npos &&
              text.find("large .run archive") == std::string::npos,
              "network failure consent screen should explain retry and authenticated offline installation");
        for (const unsigned width : {40u, 80u})
            check_width(render_screen(screen, width, false, false), width);
    }
    status.package_status_reason = "package_version_unavailable";
    const auto screen = thermal_install_consent_screen(context, status);
    check(std::any_of(screen.body.begin(), screen.body.end(), [](const auto& line) {
        return line.find("separate explicit consent") != std::string::npos;
    }), "unavailable exact version preserves separate fallback consent disclosure");
}

int main() {
    using namespace tst::wizard;
    try {
        layout_recommendation();
        thermal_install_feedback();
        std::string error;
        check(validate_pool("pool.example:3333", error), "valid pool rejected");
        check(!validate_pool("https://pool.example:3333", error), "URL scheme accepted");
        check(!validate_pool("pool.example", error), "missing port accepted");
        check(!validate_pool("pool.example:1", error), "low port accepted");
        check(!validate_pool("pool.example:19950", error), "node port accepted");
        check(validate_login("XWPpublicWalletAddress", error), "valid login rejected");
        check(!validate_login("", error), "empty login accepted");
        check(!validate_login("has space", error), "login with space accepted");
        check(validate_worker("", error), "empty worker rejected");
        check(!validate_worker(std::string("bad\nworker"), error), "control character accepted");
        check(validate_profile_name("main-1_x.y", error), "valid profile rejected");
        check(!validate_profile_name("../escape", error), "path profile accepted");
        check(validate_observatory_port("9410", error), "valid port rejected");
        check(!validate_observatory_port("80", error), "privileged port accepted");
        check(validate_electricity_rate("0.18", error), "valid rate rejected");
        check(!validate_electricity_rate("free", error), "text rate accepted");

        const auto command = startup_command("/tmp/config.json", "main");
        check(command.find("--run") != std::string::npos && command.find("--config") != std::string::npos &&
              command.find("\"/tmp/config.json\"") != std::string::npos, "startup command incomplete");

        Screen welcome;
        welcome.title = "Welcome to TST Swap Miner";
        welcome.step = "STEP 1 OF 13";
        welcome.body = {"A zero-fee Swap (XWP) Cuckaroo29s miner. This wizard only writes a configuration."};
        welcome.fields = {{"GPU / driver", "Driver unavailable: automatic layout; GPU-dependent options stay limited."}};
        Screen failure;
        failure.title = "Primary mining pool";
        failure.step = "STEP 2 OF 13";
        failure.error = "Use HOST:PORT without a scheme, path or credentials.";
        Screen cancelled;
        cancelled.title = "Setup cancelled";
        cancelled.cancelled = true;
        cancelled.body = {"No configuration was written."};
        Screen success;
        success.title = "Setup complete";
        success.success = true;
        success.fields = {{"File", "/home/example/.config/tst-swap-miner/config.json"}};
        success.body = {"Configuration saved and validated."};
        for (const auto* screen : {&welcome, &failure, &cancelled, &success}) {
            for (const unsigned width : {40u, 60u, 80u}) {
                check_width(render_screen(*screen, width, true, true), width);
                check_width(render_screen(*screen, width, false, false), width);
                const auto plain = render_screen(*screen, width, false, false);
                check(!has_color(plain), "colorless output contains ANSI color");
                check(!high_bytes(plain), "ASCII output contains non-ASCII bytes");
            }
            const auto colored = render_screen(*screen, 60, true, true);
            check(has_color(colored), "color output is missing Catppuccin spans");
        }
        Screen compatibility;
        compatibility.title = "Welcome to TST Swap Miner";
        compatibility.fields = {
            {"GPU / driver", "Detected RTX 3080 (total 12288 MiB · free 12000 MiB · reserved 512 MiB · usable 11488 MiB). CUDA driver API: CUDA 13.5 (API 13050). Kernel: Native sm_86. Compatibility: Eligible (compatible (native compiled sm_86 cubin; CUDA 13.5 (API 13050); release API baseline; physical qualification pending)). Physical qualification: pending (CUDA 13.5 / API 13050 is the release API baseline only; compatible but not physically qualified until a receipted GPU/OS/driver-release pairing is verified). Recommended layout: 12g."},
            {"Mining config", "SCH1-64K (XWP) only; single GPU; automatic tuning unavailable."},
            {"Protections", "Guardian optional (thermal limits + watchdog); Observatory optional (loopback only)."},
            {"Advanced thermal", "Aurel optional, display-only, disabled by default; no NVIDIA library is bundled. The optional authenticated lightweight installer runs only with explicit consent, requires no root and makes no system changes."}};
        for (const unsigned width : {32u, 40u, 60u, 80u, 120u}) {
            const auto rendered = render_screen(compatibility, width, false, true);
            check_width(rendered, width);
            check(rendered.find("Physical") != std::string::npos &&
                  rendered.find("qualification") != std::string::npos,
                  "compatible/unqualified state missing from setup rendering");
            check(rendered.find("automatic") != std::string::npos &&
                  rendered.find("tuning") != std::string::npos &&
                  rendered.find("unavailable") != std::string::npos,
                  "unavailable tuning disclosure missing from setup rendering");
        }
        check(render_screen(failure, 60, false, false).find("Use HOST:PORT") != std::string::npos,
              "error state not rendered");
        check(render_screen(cancelled, 60, false, true).find("No configuration was written.") != std::string::npos,
              "cancellation state not rendered");
        check(render_screen(success, 60, false, true).find("Setup complete") != std::string::npos,
              "success state not rendered");

        const auto probe = tst::hardware::probe();
        check(!probe.detail.empty(), "driverless probe has no explanation");

        const auto base = scratch();
        const auto existing = base / "config.json";
        write(existing, R"({
          "schema_version": 1,
          "default_profile": "quiet",
          "defaults": {"console": {"color": "never"}, "pool": {"endpoints": [], "login": "", "password": ""}},
          "profiles": {
            "quiet": {"console": {"compact": true, "verbosity": "quiet"}, "logging": {"event_verbosity": "quiet"}},
            "keeper": {"console": {"verbosity": "verbose"}, "worker": {"cpu_workers": 1}}
          }
        })");
        auto settings = tst::config::builtin_defaults();
        settings.pool.endpoints = {"pool.example:3333"};
        settings.pool.login = "PUBLIC-WALLET";
        settings.pool.password = "worker-secret";
        settings.statistics.persist = true;
        settings.statistics.history_enabled = true;
        check(tst::config::write_profile(existing, "main", settings, true, true, error), "profile write failed");
        const auto updated = tst::config::load_file(existing, "main");
        check(updated.pool.endpoints.size() == 1 && updated.pool.login == "PUBLIC-WALLET" &&
              updated.statistics.persist, "new profile not written");
        const auto quiet = tst::config::load_file(existing, "quiet");
        check(quiet.console.compact && quiet.console.verbosity == "quiet" &&
              quiet.logging.event_verbosity == "quiet", "existing profile behaviour not preserved");
        const auto keeper = tst::config::load_file(existing, "keeper");
        check(keeper.worker.cpu_workers == 1 && keeper.console.verbosity == "verbose",
              "second existing profile not preserved");
        const auto names = tst::config::profile_names(existing);
        check(std::find(names.begin(), names.end(), "keeper") != names.end() &&
              std::find(names.begin(), names.end(), "main") != names.end(), "profiles not preserved");

        settings.pool.login = "SECOND-WALLET";
        settings.console.compact = false;
        check(tst::config::write_profile(existing, "quiet", settings, true, false, error),
              "profile replacement failed");
        const auto replaced = tst::config::load_file(existing, "quiet");
        check(replaced.pool.login == "SECOND-WALLET" && !replaced.console.compact,
              "replacement did not update the target profile");
        check(tst::config::load_file(existing).profile == "main", "default profile unexpectedly changed");

        {
            // MOCHA-006 form rows: visible input areas, focus, placeholders, masking, banners.
            using tst::wizard::FormRow;
            tst::wizard::Screen form;
            form.step = "1 OF 2";
            form.title = "Connect to your pool";
            FormRow pool; pool.kind = FormRow::Kind::text; pool.label = "Pool address";
            pool.placeholder = "example: pool.example:3333";
            FormRow worker; worker.kind = FormRow::Kind::text; worker.label = "Worker credential";
            worker.value = "hunter2"; worker.masked = true; worker.placeholder = "optional";
            FormRow toggle; toggle.kind = FormRow::Kind::choice; toggle.label = "Guardian";
            toggle.choices = {"Disabled", "Enabled"}; toggle.selected = 0;
            toggle.choice_enabled = {true, false};
            FormRow action; action.kind = FormRow::Kind::action; action.label = "Save and exit";
            form.form = {pool, worker, toggle, action};
            form.focus = 0;
            for (const unsigned width : {32u, 40u, 60u, 80u, 120u}) {
                for (const bool unicode : {true, false}) {
                    const auto text = render_screen(form, width, false, unicode);
                    check_width(text, width);
                    check(text.find("example: pool.example:3333") != std::string::npos ||
                          width < 40, "empty field placeholder not rendered");
                    check(text.find("hunter2") == std::string::npos, "masked worker credential leaked");
                    check(text.find("Enabled") != std::string::npos && text.find("Disabled") != std::string::npos,
                          "toggle state not rendered");
                    if (!unicode)
                        for (const unsigned char c : text) check(c < 128, "ASCII form rendering used unicode");
                }
            }
            const auto wide = render_screen(form, 80, false, true);
            check(wide.find("\xe2\x80\xba Pool address") != std::string::npos, "focus marker missing");
            check(wide.find("\xe2\x96\x95") != std::string::npos, "input area missing");
            check(wide.find("*******") != std::string::npos, "masked value not shown as asterisks");
            check(wide.find("Enabled (unavailable)") != std::string::npos, "unavailable choice not visible");
            form.form[3].enabled = false;
            check(render_screen(form, 80, false, false).find("Save and exit (unavailable)") != std::string::npos,
                  "unavailable action not visible");
            form.form[3].enabled = true;
            form.focus = 3;
            const auto focused = render_screen(form, 32, true, true, 20);
            check(focused.find("[ Save and exit ]") != std::string::npos && focused.find("48;2;203;166;247m") != std::string::npos,
                  "short terminal lost focused action or visual highlighting");
            check_width(focused, 32);
            check(std::count(focused.begin(), focused.end(), '\n') < 20, "short terminal form exceeds height");
            form.banner = "Pool reachable";
            form.banner_ok = true;
            check(render_screen(form, 80, false, false).find("[OK] Pool reachable") != std::string::npos,
                  "success banner missing its non-colour indicator");
            form.banner = "Pool NOT reachable";
            form.banner_ok = false;
            check(render_screen(form, 80, false, false).find("[FAIL] Pool NOT reachable") != std::string::npos,
                  "failure banner missing its non-colour indicator");
            const auto args = tst::wizard::start_arguments("/tmp/a b;c.json", "p\"1", true);
            check(args.size() == 7 && args[0] == "--run" && args[2] == "/tmp/a b;c.json" &&
                  args[4] == "p\"1" && args[5] == "--console" && args[6] == "compact",
                  "start arguments are not passed as discrete, unquoted values");
        }

        std::filesystem::remove_all(base);
        std::cout << "PASS: " << checks << " setup wizard model, rendering and profile assertions\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << "\n";
        return 1;
    }
}
