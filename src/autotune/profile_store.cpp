// SPDX-License-Identifier: GPL-3.0-or-later
#include "profile_store.hpp"
#include "tst/naming.hpp"

#include <atomic>
#include <charconv>
#include <cstdlib>
#include <fstream>

namespace tst::autotune {
namespace {

constexpr std::string_view format = "tst-autotune-v1";

// Length-prefix variable strings and sequences so field boundaries affect the digest.
class DigestInput {
public:
    void number(std::uint64_t value) {
        for (unsigned i = 0; i < 8; ++i) {
            bytes_.push_back(static_cast<std::uint8_t>(value));
            value >>= 8;
        }
    }

    void bytes(std::span<const std::uint8_t> value) {
        number(value.size());
        bytes_.insert(bytes_.end(), value.begin(), value.end());
    }

    void text(std::string_view value) {
        number(value.size());
        bytes_.insert(bytes_.end(), value.begin(), value.end());
    }

    c29s::Hash digest() const { return c29s::blake2b256(bytes_); }

private:
    c29s::Bytes bytes_;
};

void append(DigestInput& input, const Profile& profile) {
    input.number(profile.workers);
    input.number(profile.devices.size());
    for (const auto& device : profile.devices) {
        input.text(device.uuid);
        input.number(static_cast<unsigned>(device.layout));
        input.text(device.variant);
        input.text(device.binary_sha256);
        input.text(device.kernel_sha256);
    }
}

std::filesystem::path env_path(const char* name) {
    const auto* value = std::getenv(name);
    if (!value) return {};
    std::filesystem::path path(value);
    return path.is_absolute() ? path : std::filesystem::path{};
}

} // namespace

c29s::Hash fixture_digest(const Fixture& fixture) {
    DigestInput input;
    input.text("tst-autotune-fixture-v1");
    input.number(fixture.graphs.size());
    for (const auto& graph : fixture.graphs) {
        input.bytes(graph.pre_pow);
        input.number(graph.nonce);
        input.number(graph.solutions.size());
        for (const auto& proof : graph.solutions)
            for (auto edge : proof) input.number(edge);
    }
    return input.digest();
}

std::filesystem::path default_cache_directory() {
#ifdef _WIN32
    const auto base = env_path("LOCALAPPDATA");
#else
    auto base = env_path("XDG_CACHE_HOME");
    if (base.empty()) {
        const auto home = env_path("HOME");
        if (!home.empty()) base = home / ".cache";
    }
#endif
    return base.empty() ? base : tst::naming::application_directory(base) / "autotune";
}

namespace detail {

std::string fingerprint(const Hardware& hardware, const Profile& baseline,
                        std::span<const Profile> candidates, const Package& package) {
    DigestInput input;
    input.text(format);
    input.text(hardware.cpu_model);
    input.text(hardware.cpu_topology);
    input.number(hardware.available_cpus);
    input.number(hardware.devices.size());
    for (const auto& device : hardware.devices) {
        input.text(device.uuid);
        input.text(device.target.os_arch);
        input.text(device.target.gpu_model);
        input.text(device.target.pci_id);
        input.number(device.target.compute_capability);
        input.number(device.target.total_vram_mib);
        input.text(device.target.driver);
        input.text(device.target.runtime);
    }
    input.bytes(package.fixture_digest);
    append(input, baseline);
    input.number(candidates.size());
    for (const auto& profile : candidates) append(input, profile);
    return c29s::hex(input.digest());
}

std::optional<std::size_t> load_profile(const std::filesystem::path& directory, std::string_view key,
                                        std::size_t candidates) {
    if (directory.empty()) return {};
    const auto path = directory / (std::string(key) + ".profile");
    std::error_code error;
    if (!std::filesystem::is_regular_file(std::filesystem::symlink_status(path, error)) || error) return {};
    std::ifstream file(path, std::ios::binary);
    // Bound the read even if the file changes after the metadata check.
    char buffer[128];
    file.read(buffer, sizeof(buffer));
    if (file.bad() || !file.eof()) return {};
    std::string_view record(buffer, static_cast<std::size_t>(file.gcount()));
    if (!record.starts_with(format) || record.size() <= format.size() || record[format.size()] != '\n')
        return {};
    record.remove_prefix(format.size() + 1);
    if (!record.starts_with(key) || record.size() < key.size() + 3 || record[key.size()] != '\n' ||
        !record.ends_with('\n')) return {};
    record.remove_prefix(key.size() + 1);
    record.remove_suffix(1);
    std::size_t index = 0;
    const auto end = record.data() + record.size();
    const auto parsed = std::from_chars(record.data(), end, index);
    if (parsed.ec != std::errc{} || parsed.ptr != end || index >= candidates) return {};
    return index;
}

bool save_profile(const std::filesystem::path& directory, std::string_view key, std::size_t index) {
    if (directory.empty()) return false;
    std::error_code error;
    std::filesystem::create_directories(directory, error);
    if (error) return false;

    // Reserve a unique staging directory atomically, including across processes.
    static std::atomic<std::uint64_t> serial{0};
    std::filesystem::path staging;
    for (unsigned attempt = 0; attempt < 8; ++attempt) {
        const auto suffix = std::to_string(Clock::now().time_since_epoch().count()) + "-" +
                            std::to_string(serial.fetch_add(1, std::memory_order_relaxed));
        auto path = directory / (".tmp-" + suffix);
        if (std::filesystem::create_directory(path, error)) {
            staging = std::move(path);
            break;
        }
        if (error) return false;
    }
    if (staging.empty()) return false;
    const auto temporary = staging / "profile";
    const auto destination = directory / (std::string(key) + ".profile");
    std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
    file << format << '\n' << key << '\n' << std::to_string(index) << '\n';
    file.close();
    if (!file.fail()) std::filesystem::rename(temporary, destination, error);
    const bool saved = !file.fail() && !error;
    std::filesystem::remove(temporary, error);
    std::filesystem::remove(staging, error);
    return saved;
}

} // namespace detail
} // namespace tst::autotune
