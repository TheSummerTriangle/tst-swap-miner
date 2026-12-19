// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
#include "aurel_installer.hpp"
#include "aurel_thermal.hpp"
#include "sha256.hpp"

#include <algorithm>
#include <atomic>
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <tuple>
#include <vector>
#ifndef _WIN32
#include <csignal>
#include <ctime>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#ifndef TST_TEST_SOURCE_DIR
#define TST_TEST_SOURCE_DIR "."
#endif

namespace {
using namespace tst::aurel;
using namespace tst::aurel::installer;

int checks = 0;
void check(bool ok, std::string_view why) {
    ++checks;
    if (!ok) throw std::runtime_error(std::string(why));
}

std::filesystem::path scratch() {
    return std::filesystem::temp_directory_path() /
        ("tst-aurel-installer-" +
         std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
}

void write_file(const std::filesystem::path& path, std::string_view data, int mode = 0600) {
    std::filesystem::create_directories(path.parent_path());
#ifndef _WIN32
    if (!path.parent_path().empty()) ::chmod(path.parent_path().c_str(), 0700);
#endif
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file.write(data.data(), static_cast<std::streamsize>(data.size()));
    file.close();
    if (!file) throw std::runtime_error("fixture write failed");
#ifdef _WIN32
    (void)mode;
#else
    ::chmod(path.c_str(), static_cast<mode_t>(mode));
#endif
}

std::string make_elf(const std::string& driver, unsigned machine = 62, unsigned type = 3,
                     unsigned char elf_class = 2, bool include_version = true) {
    std::string bytes(128, '\0');
    bytes[0] = 0x7f; bytes[1] = 'E'; bytes[2] = 'L'; bytes[3] = 'F';
    bytes[4] = static_cast<char>(elf_class);
    bytes[5] = 1;
    auto put16 = [&](std::size_t offset, unsigned value) {
        bytes[offset] = static_cast<char>(value & 0xff);
        bytes[offset + 1] = static_cast<char>((value >> 8) & 0xff);
    };
    put16(16, type);
    put16(18, machine);
    if (include_version) {
        bytes += driver;
        bytes.push_back('\0');
    }
    return bytes;
}

struct TarEntry {
    std::string name;
    char type = '0';
    std::string data;
    std::string linkname;
    std::uint64_t declared_size = 0;
    bool override_size = false;
};

void put_octal(char* field, std::size_t size, std::uint64_t value) {
    std::fill(field, field + size, '0');
    std::size_t pos = size - 1;
    field[pos] = '\0';
    while (pos > 0 && value) {
        field[--pos] = static_cast<char>('0' + (value & 7));
        value >>= 3;
    }
}

std::string make_tar(const std::vector<TarEntry>& entries) {
    std::string out;
    for (const auto& entry : entries) {
        std::array<char, 512> header{};
        std::strncpy(header.data(), entry.name.c_str(), 99);
        put_octal(header.data() + 100, 8, entry.type == '5' ? 0755 : 0644);
        put_octal(header.data() + 108, 8, 0);
        put_octal(header.data() + 116, 8, 0);
        const std::uint64_t size = entry.override_size ? entry.declared_size : entry.data.size();
        put_octal(header.data() + 124, 12, size);
        put_octal(header.data() + 136, 12, 0);
        std::fill(header.begin() + 148, header.begin() + 156, ' ');
        header[156] = entry.type;
        if (!entry.linkname.empty())
            std::strncpy(header.data() + 157, entry.linkname.c_str(), 99);
        std::memcpy(header.data() + 257, "ustar", 5);
        header[262] = '\0';
        std::memcpy(header.data() + 263, "00", 2);
        unsigned sum = 0;
        for (const char c : header) sum += static_cast<unsigned char>(c);
        char checksum[8];
        std::snprintf(checksum, sizeof(checksum), "%06o", sum & 0777777u);
        std::memcpy(header.data() + 148, checksum, 6);
        header[154] = '\0';
        header[155] = ' ';
        out.append(header.data(), header.size());
        if (entry.type == '0' || entry.type == '\0') {
            out.append(entry.data);
            const auto padding = (512 - (entry.data.size() % 512)) % 512;
            out.append(padding, '\0');
        }
    }
    out.append(1024, '\0');
    return out;
}

std::string package_header(const std::string& driver, const std::string& arch,
                           const std::string& version = {}, const std::string& package_arch = {}) {
    const std::string header_version = version.empty() ? driver : version;
    const std::string header_arch = package_arch.empty() ? arch : package_arch;
    std::vector<std::string> lines = {
        "#! /bin/sh",
        "CRCsum=0",
        "MD5=00000000000000000000000000000000",
        "skip=000000",
        "skip_decompress=1",
        "size_decompress=1",
        "label=\"NVIDIA Accelerated Graphics Driver for Linux-" + header_arch + " " + header_version + "\"",
        "version_string=" + header_version,
        "pkg_version=0",
        "script=./nvidia-installer",
        "targetdir=NVIDIA-Linux-" + header_arch + "-" + header_version,
        "TARGET_ARCH=\"" + header_arch + "\"",
        "END_OF_STUB"};
    std::string text;
    for (const auto& line : lines) text += line + "\n";
    const auto line_count = static_cast<std::size_t>(
        std::count(text.begin(), text.end(), '\n'));
    const auto skip = line_count + 1;
    const auto pos = text.find("skip=000000");
    char replacement[32];
    std::snprintf(replacement, sizeof(replacement), "skip=%zu", skip);
    text.replace(pos, std::strlen("skip=000000"), replacement);
    text.push_back('\0'); // placeholder replaced below
    text.pop_back();
    return text;
}

struct FixturePackage {
    std::filesystem::path path;
    std::string sha256;
};

FixturePackage make_package(const std::filesystem::path& dir, const std::string& driver,
                            const std::string& arch, const std::vector<TarEntry>& entries,
                            const std::string& header_driver = {},
                            const std::string& header_arch = {}) {
    std::filesystem::create_directories(dir);
    const auto tar_path = dir / "payload.tar";
    write_file(tar_path, make_tar(entries), 0600);
    const auto script = dir / "fake-zstd.sh";
    std::string script_text = "#!/bin/sh\nexec cat '" + tar_path.string() + "'\n";
    write_file(script, script_text, 0700);
    const auto package = dir / ("NVIDIA-Linux-" + arch + "-" + driver + ".run");
    std::string bytes = package_header(driver, arch, header_driver, header_arch);
    bytes.push_back(static_cast<char>(0x28));
    bytes.push_back(static_cast<char>(0xb5));
    bytes.push_back(static_cast<char>(0x2f));
    bytes.push_back(static_cast<char>(0xfd));
    bytes.append(64, '\0');
    write_file(package, bytes, 0600);
    std::string error;
    const auto sha = tst::crypto::file_sha256(package, error);
    check(!sha.empty(), "fixture package hash");
    return {package, sha};
}

std::vector<TarEntry> valid_entries(const std::string& library_bytes) {
    return {
        {"firmware/kernel.bin", '0', std::string(2048, 'K'), {}},
        {"libnvidia-api.so.1", '0', library_bytes, {}},
        {"LICENSE", '0', "NVIDIA Driver License Agreement fixture\n", {}},
        {"README.txt", '0', "NVIDIA driver README fixture\n", {}},
        {"supported-gpus/", '5', {}, {}},
    };
}

InstallRequest request_for(const FixturePackage& package, const std::filesystem::path& data,
                           const std::string& driver, const std::string& arch,
                           const std::filesystem::path& zstd_script,
                           const std::string& sha_override = {}) {
    InstallRequest request;
    request.package_path = package.path;
    request.expected_sha256 = sha_override.empty() ? package.sha256 : sha_override;
    request.driver_version = driver;
    request.driver_stack = "conventional_nvidia";
    request.architecture = arch;
    request.data_directory = data;
    request.zstd_executable = zstd_script.string();
    request.pci = "0000:0a:00.0";
    request.extraction_timeout_ms = 15000;
    return request;
}


#ifndef _WIN32
std::string sha256_text(std::string_view text) {
    tst::crypto::Sha256 hash;
    hash.update(text);
    return hash.finish_hex();
}

std::string http_date(std::int64_t epoch) {
    const auto value = static_cast<std::time_t>(epoch);
    std::tm tm{};
    gmtime_r(&value, &tm);
    static constexpr const char* weekdays[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
    static constexpr const char* months[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                             "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    char buffer[64]{};
    std::snprintf(buffer, sizeof(buffer), "%s, %02d %s %04d %02d:%02d:%02d +0000",
                  weekdays[tm.tm_wday], tm.tm_mday, months[tm.tm_mon], tm.tm_year + 1900,
                  tm.tm_hour, tm.tm_min, tm.tm_sec);
    return buffer;
}

std::string deb_library_member(const std::string& arch) {
    return arch == "x86_64" ? "usr/lib/x86_64-linux-gnu/libnvidia-api.so.1"
                            : "usr/lib/aarch64-linux-gnu/libnvidia-api.so.1";
}

std::vector<TarEntry> valid_deb_entries(const std::string& arch, const std::string& library_bytes) {
    return {
        {"./usr/lib/", '5', {}, {}},
        {"./" + deb_library_member(arch), '0', library_bytes, {}},
        {"./usr/share/doc/libnvidia-api1/copyright", '0', "NVIDIA Driver License Agreement fixture\n", {}},
    };
}

std::string make_ar_archive(const std::vector<std::pair<std::string, std::string>>& members) {
    std::string out = "!<arch>\n";
    for (const auto& [name, data] : members) {
        if (name.size() > 16) throw std::runtime_error("ar fixture name too long");
        std::array<char, 60> header{};
        header.fill(' ');
        std::memcpy(header.data(), name.data(), name.size());
        const std::string timestamp = "0";
        std::memcpy(header.data() + 16, timestamp.data(), timestamp.size());
        std::memcpy(header.data() + 28, "0", 1);
        std::memcpy(header.data() + 34, "0", 1);
        std::memcpy(header.data() + 40, "100644", 6);
        const std::string size = std::to_string(data.size());
        std::memcpy(header.data() + 48, size.data(), std::min<std::size_t>(size.size(), 10));
        header[58] = '`';
        header[59] = '\n';
        out.append(header.data(), header.size());
        out.append(data);
        if (data.size() % 2) out.push_back('\n');
    }
    return out;
}

struct DebFixture {
    std::filesystem::path package;
    std::filesystem::path xz_script;
    std::string sha256;
};

DebFixture make_deb_package(const std::filesystem::path& dir, const std::string& arch,
                            const std::string& driver,
                            const std::vector<TarEntry>& entries,
                            const std::string& xz_script_text = {},
                            const std::string& debian_binary = "2.0\n",
                            bool include_control = true,
                            bool include_data = true,
                            const std::string& data_member_name = "data.tar.xz") {
    std::filesystem::create_directories(dir);
    if (xz_script_text.empty()) {
        const auto tar_path = dir / "payload.tar";
        write_file(tar_path, make_tar(entries), 0600);
        const auto script = dir / "fake-xz.sh";
        write_file(script, "#!/bin/sh\nexec cat '" + tar_path.string() + "'\n", 0700);
    } else {
        write_file(dir / "fake-xz.sh", xz_script_text, 0700);
    }
    std::vector<std::pair<std::string, std::string>> members;
    members.push_back({"debian-binary", debian_binary});
    if (include_control) members.push_back({"control.tar.xz", "control-fixture"});
    if (include_data) members.push_back({data_member_name, std::string(64, 'x')});
    const auto package_name = "libnvidia-api1_" + driver + "-1_" +
        (arch == "x86_64" ? "amd64" : "arm64") + ".deb";
    const auto package = dir / package_name;
    write_file(package, make_ar_archive(members), 0600);
    std::string error;
    const auto sha = tst::crypto::file_sha256(package, error);
    check(!sha.empty(), "deb fixture hash");
    return {package, dir / "fake-xz.sh", sha};
}

InstallRequest deb_request_for(const DebFixture& package, const std::filesystem::path& data,
                               const std::string& driver, const std::string& arch,
                               const std::string& sha_override = {}) {
    InstallRequest request;
    request.package_path = package.package;
    request.expected_sha256 = sha_override.empty() ? package.sha256 : sha_override;
    request.driver_version = driver;
    request.driver_stack = "conventional_nvidia";
    request.architecture = arch;
    request.data_directory = data;
    request.xz_executable = package.xz_script.string();
    request.pci = "0000:0a:00.0";
    request.extraction_timeout_ms = 15000;
    return request;
}

std::string make_inrelease_text(const std::string& arch, std::int64_t date_epoch,
                                const std::string& packages_bytes) {
    const auto digest = sha256_text(packages_bytes);
    return "Origin: NVIDIA\n"
           "Label: NVIDIA CUDA\n"
           "Architecture: " + arch + "\n"
           "Date: " + http_date(date_epoch) + "\n"
           "SHA256:\n"
           " " + digest + " " + std::to_string(packages_bytes.size()) + " Packages.gz\n"
           "Acquire-By-Hash: no\n";
}

struct FakeCommand {
    std::filesystem::path path;
};

FakeCommand make_fake_gpgv(const std::filesystem::path& dir, const std::string& name,
                           const std::string& status_text, int exit_code,
                           bool copy_input = true) {
    std::filesystem::create_directories(dir);
    const auto status_path = dir / (name + ".status");
    write_file(status_path, status_text, 0600);
    const auto script = dir / (name + ".sh");
    const std::string text =
        "#!/bin/sh\n"
        "out=''\n"
        "input=''\n"
        "while [ \"$#\" -gt 0 ]; do\n"
        "  case \"$1\" in\n"
        "    --output) out=\"$2\"; shift 2 ;;\n"
        "    --homedir|--keyring|--status-fd) shift 2 ;;\n"
        "    *) input=\"$1\"; shift ;;\n"
        "  esac\n"
        "done\n" +
        std::string(copy_input ? "cp \"$input\" \"$out\" || exit 1\n" : ": > \"$out\"\n") +
        "cat '" + status_path.string() + "'\n"
        "exit " + std::to_string(exit_code) + "\n";
    write_file(script, text, 0700);
    return {script};
}

FakeCommand make_fake_gzip(const std::filesystem::path& dir) {
    std::filesystem::create_directories(dir);
    const auto script = dir / "fake-gzip.sh";
    write_file(script, "#!/bin/sh\nexec cat\n", 0700);
    return {script};
}

std::string packages_stanza(const std::string& version, const std::string& arch,
                            const std::string& filename, std::uint64_t size,
                            const std::string& sha256, const std::string& depends = {}) {
    std::string text = "Package: libnvidia-api1\nVersion: " + version +
        "\nArchitecture: " + arch + "\nSize: " + std::to_string(size) +
        "\nSHA256: " + sha256 + "\nFilename: ./" + filename + "\n";
    if (!depends.empty()) text += "Depends: " + depends + "\n";
    text += "Description: NVAPI runtime library\n .\n Fixture stanza.\n";
    return text;
}

struct FixtureFetch {
    std::map<std::string, std::string> bodies;
    std::map<std::string, std::uint64_t> head_lengths;
    std::map<std::string, std::uint64_t> failed_partial_bodies;
    std::map<std::string, std::uint64_t> failed_partial_headers;
    std::map<std::string, bool> incomplete_accounting;
    std::vector<std::string> requests;
    bool fail_all = false;
    bool truncate_packages = false;
};

void attach_fixture_fetch(ResolverOptions& options, FixtureFetch& fixture) {
    options.fetch_override = [&fixture](const FetchRequest& request, FetchResponse& response,
                                        std::string& error) -> bool {
        fixture.requests.push_back(request.url);
        response.request_attempted = true;
        response.accounting_complete = true;
        if (fixture.incomplete_accounting.count(request.url))
            response.accounting_complete = !fixture.incomplete_accounting[request.url];
        if (fixture.fail_all) {
            response.body_bytes_received = 0;
            response.header_bytes_received = 0;
            error = "simulated network failure";
            return false;
        }
        if (const auto failed = fixture.failed_partial_bodies.find(request.url);
            failed != fixture.failed_partial_bodies.end()) {
            response.body_bytes_received = failed->second;
            const auto header = fixture.failed_partial_headers.find(request.url);
            response.header_bytes_received = header == fixture.failed_partial_headers.end()
                ? 0 : header->second;
            error = "simulated interrupted transfer";
            return false;
        }
        if (request.head) {
            const auto it = fixture.head_lengths.find(request.url);
            if (it == fixture.head_lengths.end()) {
                error = "simulated HEAD failure";
                return false;
            }
            const auto headers = "Content-Length: " + std::to_string(it->second) + "\r\n\r\n";
            write_file(request.output, headers, 0600);
            response.effective_url = request.url;
            response.content_length = it->second;
            response.body_bytes_received = 0;
            response.header_bytes_received = headers.size();
            return true;
        }
        const auto it = fixture.bodies.find(request.url);
        if (it == fixture.bodies.end()) {
            error = "simulated 404";
            return false;
        }
        std::string body = it->second;
        if (fixture.truncate_packages &&
            request.url.find("Packages.gz") != std::string::npos && body.size() > 4) {
            body.resize(body.size() / 2);
        }
        write_file(request.output, body, 0600);
        response.effective_url = request.url;
        response.content_length = body.size();
        response.body_bytes_received = body.size();
        response.header_bytes_received = 0;
        if (fixture.incomplete_accounting.count(request.url))
            response.accounting_complete = !fixture.incomplete_accounting[request.url];
        return true;
    };
}

ResolverOptions repository_options(const std::filesystem::path& base,
                                   const FakeCommand& gpgv, const FakeCommand& gzip) {
    ResolverOptions options;
    options.gpgv_executable = gpgv.path.string();
    options.gzip_executable = gzip.path.string();
    options.cache_directory = base / "cache";
    options.metadata_timeout_seconds = 5;
    options.trusted_key_fingerprints = {"0123456789ABCDEF0123456789ABCDEF01234567"};
    options.trusted_keyring = {0x01, 0x02, 0x03};
    return options;
}

Context lite_context(const std::string& driver = "595.99.02", const std::string& arch = "x86_64") {
    Context context;
    context.linux_supported = true;
    context.driver_available = true;
    context.gpu_available = true;
    context.architecture = arch;
    context.driver_version = driver;
    context.driver_stack = "conventional_nvidia";
    context.gpu_name = "GeForce RTX 3080";
    context.pci = "0000:0a:00.0";
    return context;
}

std::string valid_fake_status(const std::string& fingerprint =
    "0123456789ABCDEF0123456789ABCDEF01234567") {
    return "[GNUPG:] NEWSIG\n"
           "[GNUPG:] GOODSIG 1234567890ABCDEF Test Repository <test@tst.invalid>\n"
           "[GNUPG:] VALIDSIG " + fingerprint + " 2026-12-16 1797367781 0 4 0 1 8 01 " +
           fingerprint + "\n";
}
#endif

void pure_contract_tests(const std::filesystem::path& base) {
    check(host_architecture() == "x86_64" || host_architecture() == "aarch64",
          "host architecture supported");
    const auto arch = host_architecture();
    const auto url = official_package_url("595.99.02", arch);
    check(url.find("https://download.nvidia.com/XFree86/") == 0 &&
          url.find("595.99.02") != std::string::npos, "official URL");
    check(official_package_url("620.70.10;rm", arch).empty(), "URL injection rejected");
    check(official_package_url("595.99.02", "unsupported").empty(), "unknown architecture rejected");
    check(official_checksum_url("595.99.02", arch) == url + ".sha256sum",
          "checksum URL suffix");

    std::string digest, error;
    check(detail::parse_sha256sum(
              "e87477958bf763070549324bd5ad6c948eba6ed210e44005b3eff84940f6e1ec  NVIDIA-Linux-x86_64-595.99.02.run\n",
              "NVIDIA-Linux-x86_64-595.99.02.run", digest, error) &&
          digest == "e87477958bf763070549324bd5ad6c948eba6ed210e44005b3eff84940f6e1ec",
          "published checksum format parsed");
    check(detail::parse_sha256sum(
              "E87477958BF763070549324BD5AD6C948EBA6ED210E44005B3EFF84940F6E1EC *NVIDIA-Linux-x86_64-595.99.02.run\r\n",
              "NVIDIA-Linux-x86_64-595.99.02.run", digest, error),
          "binary checksum format parsed");
    check(!detail::parse_sha256sum("deadbeef  NVIDIA-Linux-x86_64-595.99.02.run\n",
                                   "NVIDIA-Linux-x86_64-595.99.02.run", digest, error),
          "short digest rejected");
    check(!detail::parse_sha256sum(
              "e87477958bf763070549324bd5ad6c948eba6ed210e44005b3eff84940f6e1ec  other.run\n",
              "NVIDIA-Linux-x86_64-595.99.02.run", digest, error), "wrong filename rejected");
    check(!detail::parse_sha256sum(
              "e87477958bf763070549324bd5ad6c948eba6ed210e44005b3eff84940f6e1ec  a\n"
              "e87477958bf763070549324bd5ad6c948eba6ed210e44005b3eff84940f6e1ec  b\n",
              "a", digest, error), "multiple checksum entries rejected");

    check(detail::validate_relative_member_path("libnvidia-api.so.1", error), "plain path valid");
    const std::vector<std::string> bad_paths{
        "../escape", "/tmp/escape", "a/../../escape", "a//b", "./x", "a/./b",
        std::string("bad\0name", 8), ""};
    for (const auto& bad : bad_paths) {
        std::string message;
        check(!detail::validate_relative_member_path(bad, message), "unsafe archive path rejected");
    }

    const auto elf = make_elf("595.99.02");
    const auto good_elf = base / "good.so";
    write_file(good_elf, elf, 0600);
    check(detail::validate_elf_library(good_elf, arch, "595.99.02", error), "valid ELF accepted");
    const auto wrong_arch = base / "wrong-arch.so";
    write_file(wrong_arch, make_elf("595.99.02", arch == "x86_64" ? 183 : 62), 0600);
    check(!detail::validate_elf_library(wrong_arch, arch, "595.99.02", error),
          "wrong ELF machine rejected");
    const auto wrong_version = base / "wrong-version.so";
    write_file(wrong_version, make_elf("595.99.02"), 0600);
    check(!detail::validate_elf_library(wrong_version, arch, "620.70.10", error),
          "wrong ELF driver version rejected");
    const auto exec_elf = base / "exec.so";
    write_file(exec_elf, make_elf("595.99.02", 62, 2), 0600);
    check(!detail::validate_elf_library(exec_elf, arch, "595.99.02", error),
          "non-shared ELF rejected");
    const auto no_magic = base / "not-elf.so";
    write_file(no_magic, std::string(200, 'x'), 0600);
    check(!detail::validate_elf_library(no_magic, arch, "595.99.02", error),
          "non-ELF rejected");
}

void install_verify_remove_and_tamper(const std::filesystem::path& base,
                                      const std::string& fake_nvapi_path) {
    const auto arch = host_architecture();
    const std::string driver = "595.99.02";
    const auto data = base / "data";
    const auto pkg_dir = base / "pkg-good";
    const auto lib_dir = base / "libdir";
    std::filesystem::create_directories(lib_dir);
    std::string library_bytes;
    if (!fake_nvapi_path.empty()) {
        std::ifstream f(fake_nvapi_path, std::ios::binary);
        check(bool(f), "fake nvapi fixture readable");
        library_bytes.assign(std::istreambuf_iterator<char>(f), {});
        const auto copied = lib_dir / "libnvidia-api.so.1";
        write_file(copied, library_bytes, 0600);
    } else {
        library_bytes = make_elf(driver);
    }
    const auto package = make_package(pkg_dir, driver, arch, valid_entries(library_bytes));
    const auto script = pkg_dir / "fake-zstd.sh";
    auto request = request_for(package, data, driver, arch, script);
#ifndef _WIN32
    ::setenv("XDG_DATA_HOME", data.c_str(), 1);
#endif

    const auto result = install_verified_package(request);
    check(result.ok && result.state == "installed_private" && result.version_key == arch + "/" + driver,
          "verified private package installed");
    check(result.library_sha256.size() == 64 && result.package_sha256 == package.sha256,
          "install result hashes");
    check(result.notices.size() == 2 &&
          result.notices[0] == "versions/" + arch + "/" + driver + "/LICENSE" &&
          result.notices[1] == "versions/" + arch + "/" + driver + "/README.txt",
          "license notices preserved with relative paths");
    const auto root = install_root(data);
    const auto installed_library = root / "versions" / arch / driver / "libnvidia-api.so.1";
    const auto installed_license = root / "versions" / arch / driver / "LICENSE";
    check(std::filesystem::is_regular_file(installed_library) &&
          std::filesystem::is_regular_file(installed_license),
          "installed files exist");
#ifndef _WIN32
    struct stat st {};
    check(::stat(root.c_str(), &st) == 0 && (st.st_mode & 0777) == 0700, "private root mode 0700");
    check(::stat(installed_library.c_str(), &st) == 0 && (st.st_mode & 0777) == 0600,
          "installed library mode 0600");
#endif
    std::string reason;
    const auto active = active_private_library(driver, &reason);
    check(!active.empty() && std::filesystem::equivalent(active, installed_library),
          "verified private library discovered");
    check(active_private_library("620.70.10", &reason).empty(),
          "different driver version does not reuse private installation");

    Context context;
    context.linux_supported = true;
    context.driver_available = true;
    context.gpu_available = true;
    context.architecture = arch;
    context.driver_version = driver;
    context.driver_stack = "conventional_nvidia";
    context.gpu_name = "RTX 3080";
    context.pci = "0000:0a:00.0";
    const auto status = check_status(context, data, false);
    check(status.state == "installed_private" && status.private_verified &&
          status.version_key == arch + "/" + driver && status.library_sha256 == result.library_sha256,
          "status verifies private installation");
    check(status.private_reason.empty(), "verified private status has no error");
    check(status.system_library_available == false, "system library not mistaken for private");

    if (!fake_nvapi_path.empty()) {
        const auto telemetry = probe_aurel_thermal(ProviderOptions{true, "0000:0a:00.0", driver,
                                                                  "conventional_nvidia", {}});
        check(telemetry.library_available && telemetry.library_source == "private" &&
              telemetry.state == "available" && telemetry.hotspot.valid &&
              telemetry.memory_junction.valid,
              "provider automatically loads verified private library");
        const auto checked = check_status(context, data, true);
        check(checked.capability_available && checked.hotspot_supported &&
              checked.memory_junction_supported,
              "status probes genuine supported capabilities");
    }

    // Tamper with the installed library: verification must fail closed, provider
    // must not auto-load it, and status must report invalid private installation.
    {
        std::fstream f(installed_library, std::ios::in | std::ios::out | std::ios::binary);
        f.seekp(0, std::ios::end);
        f.write("tamper", 6);
    }
    reason.clear();
    check(active_private_library(driver, &reason).empty(), "tampered private library rejected");
    check(reason.find("hash mismatch") != std::string::npos, "tamper reason explicit");
    const auto tampered = check_status(context, data, false);
    check(tampered.state == "private_invalid" && tampered.private_installed &&
          !tampered.private_verified, "status reports tampered private installation");

    // A valid reinstall restores the installation atomically.
    const auto reinstalled = install_verified_package(request);
    check(reinstalled.ok && !active_private_library(driver, &reason).empty(),
          "valid reinstall restores private installation");

    std::string remove_error;
    check(remove_private_installation(data, remove_error), "remove private installation");
    check(!std::filesystem::exists(root), "private root removed");
    check(active_private_library(driver, &reason).empty(), "removed installation no longer active");
    check(remove_private_installation(data, remove_error), "remove idempotent");
    check(remove_error.empty(), "remove idempotent error");
}

void malicious_archive_tests(const std::filesystem::path& base) {
    const auto arch = host_architecture();
    const std::string driver = "595.99.02";
    const auto library = make_elf(driver);
    auto expect_rejected = [&](const char* label, const std::vector<TarEntry>& entries,
                               const std::string& header_driver = {},
                               const std::string& header_arch = {},
                               const std::string& sha_override = {}) {
        const auto data = base / ("mal-" + std::string(label));
        const auto pkg_dir = base / ("pkg-" + std::string(label));
        const auto package = make_package(pkg_dir, driver, arch, entries, header_driver, header_arch);
        const auto script = pkg_dir / "fake-zstd.sh";
        const auto request = request_for(package, data, driver, arch, script, sha_override);
        const auto result = install_verified_package(request);
        check(!result.ok, label);
        check(!std::filesystem::exists(install_root(data) / "manifest.json"),
              std::string(label) + ": failed install published a manifest");
    };
    expect_rejected("path traversal rejected",
        {{"libnvidia-api.so.1", '0', library, {}},
         {"LICENSE", '0', "license\n", {}},
         {"../escape.txt", '0', "escape\n", {}}});
    expect_rejected("absolute archive path rejected",
        {{"libnvidia-api.so.1", '0', library, {}},
         {"LICENSE", '0', "license\n", {}},
         {"/tmp/tst-aurel-escape.txt", '0', "escape\n", {}}});
    expect_rejected("symlink archive member rejected",
        {{"libnvidia-api.so.1", '2', {}, "../escape"}, {"LICENSE", '0', "license\n", {}}});
    expect_rejected("hardlink archive member rejected",
        {{"libnvidia-api.so.1", '1', {}, "LICENSE"}, {"LICENSE", '0', "license\n", {}}});
    expect_rejected("duplicate library rejected",
        {{"libnvidia-api.so.1", '0', library, {}},
         {"libnvidia-api.so.1", '0', library, {}},
         {"LICENSE", '0', "license\n", {}}});
    expect_rejected("missing license rejected",
        {{"libnvidia-api.so.1", '0', library, {}}});
    expect_rejected("missing library rejected",
        {{"LICENSE", '0', "license\n", {}}});
    expect_rejected("oversized member rejected",
        {{"libnvidia-api.so.1", '0', library, {}, 999999999999ULL, true},
         {"LICENSE", '0', "license\n", {}}});
    expect_rejected("wrong ELF architecture rejected",
        {{"libnvidia-api.so.1", '0', make_elf(driver, arch == "x86_64" ? 183 : 62), {}},
         {"LICENSE", '0', "license\n", {}}});
    expect_rejected("wrong ELF version identity rejected",
        {{"libnvidia-api.so.1", '0', make_elf("620.70.10"), {}},
         {"LICENSE", '0', "license\n", {}}});
    expect_rejected("package header version mismatch rejected",
        valid_entries(library), "620.70.10");
    expect_rejected("package header architecture mismatch rejected",
        valid_entries(library), {}, arch == "x86_64" ? "aarch64" : "x86_64");
    expect_rejected("package checksum mismatch rejected",
        valid_entries(library), {}, {}, std::string(64, '0'));
    check(!std::filesystem::exists(base / "escape.txt") &&
          !std::filesystem::exists(base / "mal-path traversal rejected" / "escape.txt"),
          "traversal archive did not write an escape file");

    // Replacing a working installation with a malicious one leaves the previous
    // installation and manifest intact.
    const auto data = base / "rollback-data";
#ifndef _WIN32
    ::setenv("XDG_DATA_HOME", data.c_str(), 1);
#endif
    const auto good_dir = base / "rollback-good";
    const auto bad_dir = base / "rollback-bad";
    const auto good = make_package(good_dir, driver, arch, valid_entries(library));
    const auto script = good_dir / "fake-zstd.sh";
    const auto first = install_verified_package(request_for(good, data, driver, arch, script));
    check(first.ok, "rollback baseline install");
    const auto before = active_private_library(driver);
    check(!before.empty(), "rollback baseline active");
    std::string before_hash;
    {
        std::string error;
        before_hash = tst::crypto::file_sha256(before, error);
    }
    const auto bad = make_package(bad_dir, driver, arch,
        {{"libnvidia-api.so.1", '0', library, {}},
         {"LICENSE", '0', "license\n", {}},
         {"../escape.txt", '0', "escape\n", {}}});
    const auto bad_script = bad_dir / "fake-zstd.sh";
    const auto failed = install_verified_package(request_for(bad, data, driver, arch, bad_script));
    check(!failed.ok && failed.reason == "package_extraction_invalid",
          "malicious replacement rejected");
    std::string after_hash;
    {
        std::string error;
        after_hash = tst::crypto::file_sha256(active_private_library(driver), error);
    }
    check(before_hash == after_hash, "failed replacement preserved previous installation");

    // Existing root symlink substitution is refused before any write.
    const auto symlink_data = base / "symlink-data";
    std::filesystem::create_directories(symlink_data / "tst-miner");
    const auto outside = base / "outside-target";
    std::filesystem::create_directories(outside);
#ifndef _WIN32
    std::filesystem::create_directory_symlink(outside, symlink_data / "tst-miner" / "aurel");
    const auto symlink_pkg = make_package(base / "symlink-pkg", driver, arch,
                                          valid_entries(library));
    const auto symlink_result = install_verified_package(request_for(
        symlink_pkg, symlink_data, driver, arch, base / "symlink-pkg" / "fake-zstd.sh"));
    check(!symlink_result.ok && symlink_result.reason == "private_directory_unsafe",
          "symlink private root rejected");
    check(std::filesystem::is_empty(outside), "symlink private root not written through");
#endif

    // Root removal refuses symlink substitution.
#ifndef _WIN32
    std::string remove_error;
    check(!remove_private_installation(symlink_data, remove_error),
          "remove refuses untrusted symlink root");
    check(std::filesystem::exists(outside), "remove did not follow symlink");
#endif
}

} // namespace

#ifndef _WIN32
void deb_install_and_malicious_tests(const std::filesystem::path& base,
                                     const std::string& fake_nvapi_path) {
    const auto arch = host_architecture();
    const std::string driver = "595.99.02";
    std::string library_bytes;
    if (!fake_nvapi_path.empty()) {
        std::ifstream file(fake_nvapi_path, std::ios::binary);
        check(bool(file), "fake nvapi readable for deb fixture");
        library_bytes.assign(std::istreambuf_iterator<char>(file), {});
    } else {
        library_bytes = make_elf(driver);
    }
    const auto data = base / "deb-data";
    const auto fixture = make_deb_package(base / "deb-good", arch, driver,
                                          valid_deb_entries(arch, library_bytes));
    const auto request = deb_request_for(fixture, data, driver, arch);
    const auto installed = install_verified_package(request);
    check(installed.ok && installed.state == "installed_private" &&
          installed.acquisition_method == "offline_deb" && installed.package_format == "deb" &&
          installed.package_bytes > 0, "offline .deb installed through common state machine");
    check(installed.notices.size() == 1 &&
          installed.notices[0] == "versions/" + arch + "/" + driver + "/copyright",
          ".deb copyright notice preserved");
    check(installed.notices.size() <= 8, "notice bound");
    const auto root = install_root(data);
    const auto installed_library = root / "versions" / arch / driver / "libnvidia-api.so.1";
    const auto installed_copyright = root / "versions" / arch / driver / "copyright";
    check(std::filesystem::is_regular_file(installed_library) &&
          std::filesystem::is_regular_file(installed_copyright), ".deb outputs exist");
    std::string hash_error;
    check(tst::crypto::file_sha256(installed_library, hash_error) == installed.library_sha256,
          "installed .deb library hash matches result");
    const auto manifest_text = [&]() {
        std::ifstream file(root / "manifest.json", std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(file), {});
    }();
    check(manifest_text.find("\"schema_version\": 2") != std::string::npos &&
          manifest_text.find("\"acquisition_method\": \"offline_deb\"") != std::string::npos &&
          manifest_text.find("\"package_format\": \"deb\"") != std::string::npos &&
          manifest_text.find("\"notices\"") != std::string::npos,
          ".deb manifest records schema v2 provenance");
    Context context = lite_context(driver, arch);
    context.linux_supported = true;
    const auto status = check_status(context, data, false, false);
    check(status.private_verified && status.acquisition_method == "offline_deb" &&
          status.package_format == "deb" && status.package_bytes == installed.package_bytes &&
          status.package_status == "installed", "status reports .deb provenance");

    // Legitimate in-archive symlink is resolved without creating a filesystem symlink.
    const auto symlink_dir = base / "deb-symlink";
    std::vector<TarEntry> symlink_entries;
    symlink_entries.push_back({"./usr/lib/", '5', {}, {}});
    symlink_entries.push_back({"./" + deb_library_member(arch), '2', {}, "libnvidia-api.so.1.595.99.02"});
    symlink_entries.push_back({"./usr/lib/x86_64-linux-gnu/libnvidia-api.so.1.595.99.02", '0', library_bytes, {}});
    if (arch == "aarch64") {
        symlink_entries.pop_back();
        symlink_entries.push_back({"./usr/lib/aarch64-linux-gnu/libnvidia-api.so.1.595.99.02", '0', library_bytes, {}});
    }
    symlink_entries.push_back({"./usr/share/doc/libnvidia-api1/copyright", '0', "license fixture\n", {}});
    const auto symlink_fixture = make_deb_package(symlink_dir, arch, driver, symlink_entries);
    const auto symlink_result = install_verified_package(
        deb_request_for(symlink_fixture, base / "deb-symlink-data", driver, arch));
    check(symlink_result.ok && symlink_result.library_sha256 == installed.library_sha256,
          "legitimate archive symlink resolved safely");

    auto expect_deb_rejected = [&](const char* label, const DebFixture& fixture_in,
                                   const std::string& expected_reason = {}) {
        const auto result = install_verified_package(
            deb_request_for(fixture_in, base / ("deb-mal-" + std::string(label)), driver, arch));
        check(!result.ok, std::string(label) + " accepted");
        if (!expected_reason.empty())
            check(result.reason == expected_reason,
                  std::string(label) + " reason mismatch: " + result.reason);
        check(!std::filesystem::exists(install_root(base / ("deb-mal-" + std::string(label))) / "manifest.json"),
              std::string(label) + " published a manifest");
    };
    auto malformed_fixture = [&](const char* label, const std::vector<TarEntry>& entries,
                                 const std::string& script = {}) {
        return make_deb_package(base / ("deb-pkg-" + std::string(label)), arch, driver, entries, script);
    };
    expect_deb_rejected("path traversal rejected",
        malformed_fixture("traversal",
            {{"../escape.txt", '0', "escape\n", {}},
             {"./" + deb_library_member(arch), '0', library_bytes, {}},
             {"./usr/share/doc/libnvidia-api1/copyright", '0', "license\n", {}}}),
        "package_extraction_invalid");
    expect_deb_rejected("absolute path rejected",
        malformed_fixture("absolute",
            {{"/tmp/escape.txt", '0', "escape\n", {}},
             {"./" + deb_library_member(arch), '0', library_bytes, {}},
             {"./usr/share/doc/libnvidia-api1/copyright", '0', "license\n", {}}}),
        "package_extraction_invalid");
    expect_deb_rejected("unsafe absolute symlink rejected",
        malformed_fixture("abs-symlink",
            {{"./" + deb_library_member(arch), '2', {}, "/etc/passwd"},
             {"./usr/share/doc/libnvidia-api1/copyright", '0', "license\n", {}}}),
        "package_extraction_invalid");
    expect_deb_rejected("escaping symlink rejected",
        malformed_fixture("escape-symlink",
            {{"./" + deb_library_member(arch), '2', {}, "../../../../etc/passwd"},
             {"./usr/share/doc/libnvidia-api1/copyright", '0', "license\n", {}}}),
        "package_extraction_invalid");
    expect_deb_rejected("symlink loop rejected",
        malformed_fixture("loop-symlink",
            {{"./" + deb_library_member(arch), '2', {}, "libnvidia-api.so.1"},
             {"./usr/share/doc/libnvidia-api1/copyright", '0', "license\n", {}}}),
        "package_extraction_invalid");
    expect_deb_rejected("hardlink rejected",
        malformed_fixture("hardlink",
            {{"./" + deb_library_member(arch), '1', {}, "./usr/share/doc/libnvidia-api1/copyright"},
             {"./usr/share/doc/libnvidia-api1/copyright", '0', "license\n", {}}}),
        "package_extraction_invalid");
    expect_deb_rejected("duplicate archive member rejected",
        malformed_fixture("duplicate",
            {{"./" + deb_library_member(arch), '0', library_bytes, {}},
             {"./" + deb_library_member(arch), '0', library_bytes, {}},
             {"./usr/share/doc/libnvidia-api1/copyright", '0', "license\n", {}}}),
        "package_extraction_invalid");
    expect_deb_rejected("missing copyright rejected",
        malformed_fixture("missing-copyright",
            {{"./" + deb_library_member(arch), '0', library_bytes, {}}}),
        "package_extraction_invalid");
    expect_deb_rejected("missing library rejected",
        malformed_fixture("missing-library",
            {{"./usr/share/doc/libnvidia-api1/copyright", '0', "license\n", {}}}),
        "package_extraction_invalid");
    expect_deb_rejected("oversized member rejected",
        malformed_fixture("oversized",
            {{"./" + deb_library_member(arch), '0', library_bytes, {}, 200ULL * 1024ULL * 1024ULL, true},
             {"./usr/share/doc/libnvidia-api1/copyright", '0', "license\n", {}}}),
        "package_extraction_invalid");
    expect_deb_rejected("wrong ELF architecture rejected",
        malformed_fixture("wrong-arch",
            valid_deb_entries(arch, make_elf(driver, arch == "x86_64" ? 183 : 62))),
        "package_extraction_invalid");
    expect_deb_rejected("wrong ELF driver version rejected",
        malformed_fixture("wrong-version",
            valid_deb_entries(arch, make_elf("620.70.10"))),
        "package_extraction_invalid");
    expect_deb_rejected("unsupported compression rejected",
        make_deb_package(base / "deb-pkg-gzip", arch, driver, valid_deb_entries(arch, library_bytes),
                         {}, "2.0\n", true, true, "data.tar.gz"),
        "package_extraction_invalid");
    expect_deb_rejected("missing control member rejected",
        make_deb_package(base / "deb-pkg-no-control", arch, driver, valid_deb_entries(arch, library_bytes),
                         {}, "2.0\n", false, true),
        "package_extraction_invalid");
    expect_deb_rejected("missing data member rejected",
        make_deb_package(base / "deb-pkg-no-data", arch, driver, valid_deb_entries(arch, library_bytes),
                         {}, "2.0\n", true, false),
        "package_extraction_invalid");
    expect_deb_rejected("bad debian-binary version rejected",
        make_deb_package(base / "deb-pkg-bad-version", arch, driver, valid_deb_entries(arch, library_bytes),
                         {}, "3.0\n"),
        "package_extraction_invalid");
    {
        const auto good = make_deb_package(base / "deb-pkg-wrong-sha", arch, driver,
                                           valid_deb_entries(arch, library_bytes));
        const auto wrong = install_verified_package(
            deb_request_for(good, base / "deb-mal-wrong-sha", driver, arch, std::string(64, '0')));
        check(!wrong.ok && wrong.reason == "package_sha256_mismatch",
              "wrong .deb package hash rejected");
    }

    // Malformed tar header checksum.
    {
        auto tar = make_tar(valid_deb_entries(arch, library_bytes));
        tar[0] = 'X';
        const auto dir = base / "deb-pkg-bad-tar";
        std::filesystem::create_directories(dir);
        const auto tar_path = dir / "payload.tar";
        write_file(tar_path, tar, 0600);
        const auto script = "#!/bin/sh\nexec cat '" + tar_path.string() + "'\n";
        expect_deb_rejected("malformed tar checksum rejected",
            make_deb_package(dir, arch, driver, {}, script), "package_extraction_invalid");
    }
    // Truncated tar stream.
    {
        auto tar = make_tar(valid_deb_entries(arch, library_bytes));
        tar.resize(600);
        const auto dir = base / "deb-pkg-truncated";
        std::filesystem::create_directories(dir);
        const auto tar_path = dir / "payload.tar";
        write_file(tar_path, tar, 0600);
        const auto script = "#!/bin/sh\nexec cat '" + tar_path.string() + "'\n";
        expect_deb_rejected("truncated tar rejected",
            make_deb_package(dir, arch, driver, {}, script), "package_extraction_invalid");
    }
    // Decompressor failure after emitting a complete tar must still fail closed.
    {
        const auto dir = base / "deb-pkg-interrupted";
        std::filesystem::create_directories(dir);
        const auto tar_path = dir / "payload.tar";
        write_file(tar_path, make_tar(valid_deb_entries(arch, library_bytes)), 0600);
        const auto script = "#!/bin/sh\ncat '" + tar_path.string() + "'\nexit 1\n";
        expect_deb_rejected("interrupted decompressor rejected",
            make_deb_package(dir, arch, driver, {}, script), "package_extraction_invalid");
    }
    // Duplicate ar members.
    {
        const auto dir = base / "deb-pkg-ar-duplicate";
        std::filesystem::create_directories(dir);
        const auto package = dir / "libnvidia-api1_595.99.02-1_amd64.deb";
        write_file(package, make_ar_archive({
            {"debian-binary", "2.0\n"},
            {"debian-binary", "2.0\n"},
            {"control.tar.xz", "control"},
            {"data.tar.xz", "data"}}), 0600);
        std::string error;
        const auto sha = tst::crypto::file_sha256(package, error);
        const DebFixture duplicate_fixture{package, dir / "fake-xz.sh", sha};
        expect_deb_rejected("duplicate ar member rejected", duplicate_fixture, "package_extraction_invalid");
    }
    // Non-ar corrupt package.
    {
        const auto dir = base / "deb-pkg-bad-ar";
        std::filesystem::create_directories(dir);
        const auto package = dir / "libnvidia-api1_595.99.02-1_amd64.deb";
        write_file(package, "!<arch>\ncorrupt", 0600);
        std::string error;
        const auto sha = tst::crypto::file_sha256(package, error);
        const DebFixture corrupt_ar_fixture{package, dir / "fake-xz.sh", sha};
        expect_deb_rejected("malformed ar archive rejected", corrupt_ar_fixture, "package_extraction_invalid");
    }

    // Failed .deb replacement preserves the previous verified installation.
    const auto rollback_data = base / "deb-rollback-data";
    const auto good_fixture = make_deb_package(base / "deb-rollback-good", arch, driver,
                                               valid_deb_entries(arch, library_bytes));
    const auto first = install_verified_package(
        deb_request_for(good_fixture, rollback_data, driver, arch));
    check(first.ok, "rollback baseline .deb install");
    const auto root_before = install_root(rollback_data);
    std::string before_error;
    const auto before_hash = tst::crypto::file_sha256(
        root_before / "versions" / arch / driver / "libnvidia-api.so.1", before_error);
    const auto bad_fixture = make_deb_package(base / "deb-rollback-bad", arch, driver,
        {{"../escape", '0', "x", {}},
         {"./" + deb_library_member(arch), '0', library_bytes, {}},
         {"./usr/share/doc/libnvidia-api1/copyright", '0', "license\n", {}}});
    const auto failed = install_verified_package(
        deb_request_for(bad_fixture, rollback_data, driver, arch));
    check(!failed.ok, "malicious .deb replacement rejected");
    std::string after_error;
    const auto after_hash = tst::crypto::file_sha256(
        root_before / "versions" / arch / driver / "libnvidia-api.so.1", after_error);
    check(before_hash == after_hash && !before_hash.empty(),
          "failed .deb replacement preserved previous installation");

    // Corrupted private manifest fails closed.
    {
        std::fstream manifest(root_before / "manifest.json", std::ios::in | std::ios::out | std::ios::binary);
        manifest.seekp(0);
        manifest.write("!", 1);
    }
    {
        Context corrupt_context = lite_context(driver, arch);
        const auto corrupt_status = check_status(corrupt_context, rollback_data, false, false);
        check(!corrupt_status.private_verified && corrupt_status.state == "private_invalid",
              "corrupted private manifest fails closed");
    }
}
#endif

#ifndef _WIN32
std::string read_fixture_file(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    check(bool(file), "fixture file readable");
    return std::string(std::istreambuf_iterator<char>(file), {});
}

void write_private_fixture(const std::filesystem::path& base, const std::filesystem::path& path,
                           std::string_view data) {
    std::filesystem::create_directories(path.parent_path());
    auto current = path.parent_path();
    const auto base_text = base.lexically_normal().string();
    while (current.lexically_normal().string().rfind(base_text, 0) == 0) {
        ::chmod(current.c_str(), 0700);
        if (current.lexically_normal() == base.lexically_normal()) break;
        const auto parent = current.parent_path();
        if (parent == current) break;
        current = parent;
    }
    write_file(path, data, 0600);
}

void repository_parsing_and_signature_tests(const std::filesystem::path& base) {
    std::string upstream, revision, error;
    check(detail::parse_deb_version("620.70.10-1", upstream, revision, error) &&
          upstream == "620.70.10" && revision == "1", "deb version parsed");
    check(detail::parse_deb_version("1:620.70.10-12", upstream, revision, error) &&
          upstream == "620.70.10" && revision == "12", "deb epoch/revision parsed");
    for (const std::string bad : {"620.70.10", "620.70.10-", "-1", "620.70.10-x",
                                  "620.70.10;rm-1", "1:bad-1", "620.70.10-1234567890"}) {
        check(!detail::parse_deb_version(bad, upstream, revision, error),
              "malformed deb version rejected: " + bad);
    }

    const std::string packages = packages_stanza("595.99.02-1", "amd64",
        "libnvidia-api1_595.99.02-1_amd64.deb", 390000,
        std::string(64, 'a'), "libc6 (>= 2.34)");
    const auto inrelease_text = make_inrelease_text("x86_64", 1797367781, packages);
    detail::InReleaseMetadata metadata;
    check(detail::parse_repository_inrelease(inrelease_text, "x86_64", metadata, error) &&
          metadata.origin == "NVIDIA" && metadata.label == "NVIDIA CUDA" &&
          metadata.architecture == "x86_64" && metadata.sha256_entries.size() == 1 &&
          metadata.sha256_entries[0].filename == "Packages.gz" &&
          metadata.sha256_entries[0].size == packages.size(), "valid InRelease parsed");
    auto bad_metadata = inrelease_text;
    bad_metadata.replace(bad_metadata.find("Origin: NVIDIA"), 14, "Origin: EVIL!!");
    check(!detail::parse_repository_inrelease(bad_metadata, "x86_64", metadata, error),
          "wrong repository origin rejected");
    check(!detail::parse_repository_inrelease(inrelease_text, "sbsa", metadata, error),
          "wrong repository architecture rejected");
    auto duplicate_field = inrelease_text;
    duplicate_field += "Date: Tue, 15 Dec 2026 04:27:19 +0000\n";
    check(!detail::parse_repository_inrelease(duplicate_field, "x86_64", metadata, error),
          "duplicate repository field rejected");
    auto bad_date = inrelease_text;
    const auto date_start = bad_date.find("Date: ");
    bad_date.replace(date_start, 31, "Date: not-a-date");
    check(!detail::parse_repository_inrelease(bad_date, "x86_64", metadata, error),
          "malformed InRelease date rejected");
    auto bad_hash = inrelease_text;
    const auto hash_pos = bad_hash.find(" " + sha256_text(packages));
    bad_hash.replace(hash_pos + 1, 64, std::string(64, 'z'));
    check(!detail::parse_repository_inrelease(bad_hash, "x86_64", metadata, error),
          "malformed InRelease digest rejected");

    const auto sha1 = std::string(64, '1');
    const auto sha2 = std::string(64, '2');
    const auto index = packages_stanza("595.99.02-1", "amd64",
            "libnvidia-api1_595.99.02-1_amd64.deb", 100, sha1) + "\n" +
        packages_stanza("595.99.02-2", "amd64",
            "libnvidia-api1_595.99.02-2_amd64.deb", 200, sha2) + "\n" +
        packages_stanza("595.99.02-1", "arm64",
            "libnvidia-api1_595.99.02-1_arm64.deb", 300, sha1) + "\n" +
        packages_stanza("620.70.10-1", "amd64",
            "libnvidia-api1_620.70.10-1_amd64.deb", 400, sha1);
    detail::PackageMatch match;
    std::string reason;
    check(detail::parse_packages_index(index, "amd64", "595.99.02", match, error, reason) &&
          match.revision == "2" && match.version == "595.99.02-2" &&
          match.filename == "libnvidia-api1_595.99.02-2_amd64.deb" &&
          match.sha256 == sha2 && match.size == 200,
          "highest Debian package revision selected deterministically");
    const auto conflict = packages_stanza("595.99.02-1", "amd64",
            "libnvidia-api1_595.99.02-1_amd64.deb", 100, sha1) + "\n" +
        packages_stanza("595.99.02-1", "amd64",
            "libnvidia-api1_595.99.02-1_amd64.deb", 200, sha2);
    check(!detail::parse_packages_index(conflict, "amd64", "595.99.02", match, error, reason) &&
          reason == "ambiguous_package_metadata", "conflicting duplicate package rejected");
    check(!detail::parse_packages_index(index, "amd64", "600.00.00", match, error, reason) &&
          reason == "package_version_unavailable", "missing exact driver version rejected");
    const auto traversal_filename = packages_stanza("595.99.02-1", "amd64",
        "../libnvidia-api1_595.99.02-1_amd64.deb", 100, sha1);
    check(!detail::parse_packages_index(traversal_filename, "amd64", "595.99.02",
                                        match, error, reason) &&
          reason == "package_metadata_malformed", "unsafe package filename rejected");
    const auto bad_sha = packages_stanza("595.99.02-1", "amd64",
        "libnvidia-api1_595.99.02-1_amd64.deb", 100, "deadbeef");
    check(!detail::parse_packages_index(bad_sha, "amd64", "595.99.02", match, error, reason),
          "short package digest rejected");

    // Real GnuPG signature fixture (public test key only).
    const auto source = std::filesystem::path(TST_TEST_SOURCE_DIR);
    const auto fixture_dir = source / "tests" / "fixtures" / "aurel-repo";
    const auto keyring = fixture_dir / "test-keyring.gpg";
    const auto inrelease_fixture = fixture_dir / "InRelease.valid";
    const std::string test_fingerprint = "78DB24B118043AF1AE3B823648890D4886B07FE9";
    const auto gpgv = std::filesystem::path("/usr/bin/gpgv");
    if (std::filesystem::is_regular_file(gpgv)) {
        std::string signing_fingerprint, signing_uid;
        check(detail::verify_repository_signature(gpgv, keyring, inrelease_fixture,
                base / "verified-real.txt", {test_fingerprint}, 5000,
                signing_fingerprint, signing_uid, error) &&
              signing_fingerprint == test_fingerprint &&
              signing_uid.find("TST Aurel Test Repository") != std::string::npos,
              "real signed repository metadata accepted: " + error);
        auto tampered = read_fixture_file(inrelease_fixture);
        const auto pos = tampered.find("NVIDIA CUDA");
        tampered.replace(pos, 11, "NVIDIA EVIL");
        const auto tampered_path = base / "InRelease.tampered";
        write_file(tampered_path, tampered, 0600);
        check(!detail::verify_repository_signature(gpgv, keyring, tampered_path,
                base / "verified-tampered.txt", {test_fingerprint}, 5000,
                signing_fingerprint, signing_uid, error),
              "tampered signed metadata rejected");
        check(!detail::verify_repository_signature(gpgv, keyring, inrelease_fixture,
                base / "verified-untrusted.txt",
                {"0000000000000000000000000000000000000000"}, 5000,
                signing_fingerprint, signing_uid, error),
              "untrusted signing identity rejected");
    }

    const auto scripts = base / "signature-scripts";
    const auto dummy_keyring = base / "dummy-keyring.gpg";
    write_file(dummy_keyring, "dummy", 0600);
    auto expect_signature_failure = [&](const char* label, const std::string& status,
                                        int exit_code, bool copy = true) {
        const auto fake = make_fake_gpgv(scripts, label, status, exit_code, copy);
        std::string fpr, uid, sig_error;
        const auto input = base / ("sig-" + std::string(label) + ".txt");
        write_file(input, inrelease_text, 0600);
        check(!detail::verify_repository_signature(fake.path, dummy_keyring, input,
                base / ("sig-" + std::string(label) + ".out"),
                {"0123456789ABCDEF0123456789ABCDEF01234567"}, 5000,
                fpr, uid, sig_error),
              std::string(label) + " signature accepted");
    };
    expect_signature_failure("expired",
        "[GNUPG:] EXPKEYSIG 1234567890ABCDEF Test\n"
        "[GNUPG:] ERRSIG 1234567890ABCDEF 1 8 01 1797367781 9 1234567890ABCDEF\n", 2);
    expect_signature_failure("revoked",
        "[GNUPG:] REVKEYSIG 1234567890ABCDEF Test\n", 2);
    expect_signature_failure("badsig",
        "[GNUPG:] BADSIG 1234567890ABCDEF Test\n", 2);
    expect_signature_failure("multiple",
        valid_fake_status() + valid_fake_status(), 0);
    expect_signature_failure("missing_vitalsig",
        "[GNUPG:] NEWSIG\n[GNUPG:] GOODSIG 1234 Test\n", 0);
    expect_signature_failure("untrusted",
        valid_fake_status("9999999999999999999999999999999999999999"), 0);
    expect_signature_failure("no_output", valid_fake_status(), 0, false);

    // Valid fake status used by resolver tests.
    {
        const auto fake = make_fake_gpgv(scripts, "valid", valid_fake_status(), 0);
        std::string fpr, uid, sig_error;
        const auto input = base / "sig-valid.txt";
        write_file(input, inrelease_text, 0600);
        check(detail::verify_repository_signature(fake.path, dummy_keyring, input,
                base / "sig-valid.out",
                {"0123456789ABCDEF0123456789ABCDEF01234567"}, 5000,
                fpr, uid, sig_error) &&
              fpr == "0123456789ABCDEF0123456789ABCDEF01234567" &&
              uid.find("Test Repository") != std::string::npos,
              "valid fake signature status accepted: " + sig_error);
    }
}

void resolver_tests(const std::filesystem::path& base) {
    const auto scripts = base / "resolver-scripts";
    const auto gpgv = make_fake_gpgv(scripts, "gpgv", valid_fake_status(), 0);
    const auto gzip = make_fake_gzip(scripts);
    const std::string base13 = "https://developer.download.nvidia.com/compute/cuda/repos/debian13/x86_64";
    const std::string base12 = "https://developer.download.nvidia.com/compute/cuda/repos/debian12/x86_64";
    const std::string package_name = "libnvidia-api1_595.99.02-1_amd64.deb";
    const std::string package_sha = sha256_text("synthetic-deb-bytes");
    const std::string packages = packages_stanza("595.99.02-1", "amd64", package_name,
                                                 415948, package_sha, "libc6 (>= 2.34)");
    const auto now = static_cast<std::int64_t>(std::time(nullptr));
    const auto inrelease = make_inrelease_text("x86_64", now, packages);

    const auto cache_root = base / "resolve-cache";
    const auto options_gpgv = gpgv;
    const auto options_gzip = gzip;
    ResolverOptions options = repository_options(base, options_gpgv, options_gzip);
    options.cache_directory = cache_root;
    FixtureFetch fixture;
    fixture.bodies[base13 + "/InRelease"] = inrelease;
    fixture.bodies[base13 + "/Packages.gz"] = packages;
    attach_fixture_fetch(options, fixture);
    const auto context = lite_context();
    const auto resolved = resolve_standalone_package(context, base / "resolve-data", options, {});
    check(resolved.available && resolved.repository_identity == "debian13/x86_64" &&
          resolved.package_filename == package_name && resolved.package_revision == "1" &&
          resolved.package_sha256 == package_sha && resolved.package_bytes == 415948 &&
          resolved.repository_metadata_bytes == inrelease.size() + packages.size() &&
          resolved.metadata_network_bytes == inrelease.size() + packages.size() &&
          resolved.total_network_bytes == inrelease.size() + packages.size() &&
          resolved.signing_key_fingerprint == "0123456789ABCDEF0123456789ABCDEF01234567" &&
          resolved.cache_utilization == "metadata_download" &&
          fixture.requests.size() == 2,
          "resolver authenticated metadata and selected exact package: " + resolved.reason + " " + resolved.detail);

    fixture.requests.clear();
    const auto cached = resolve_standalone_package(context, base / "resolve-data", options, {});
    check(cached.available && cached.metadata_network_bytes == 0 &&
          cached.total_network_bytes == 0 && cached.cache_utilization == "metadata_cache_hit" &&
          fixture.requests.empty(),
          "fresh cached authenticated metadata reused without network");

    const auto cache_packages_path = cache_root / "repos" / "debian13" / "x86_64" / "Packages.gz";
    write_file(cache_packages_path, "tampered-cache-packages", 0600);
    fixture.requests.clear();
    const auto cache_tampered = resolve_standalone_package(context, base / "resolve-data", options, {});
    check(cache_tampered.available &&
          cache_tampered.cache_utilization.find("cache_rejected") != std::string::npos &&
          cache_tampered.metadata_network_bytes == packages.size() &&
          fixture.requests.size() == 1 &&
          fixture.requests[0] == base13 + "/Packages.gz",
          "tampered cached package index rejected and re-fetched");

    write_file(cache_root / "repos" / "debian13" / "x86_64" / "InRelease", "not-signed", 0600);
    fixture.requests.clear();
    const auto cache_inrelease_tampered = resolve_standalone_package(
        context, base / "resolve-data", options, {});
    check(cache_inrelease_tampered.available &&
          cache_inrelease_tampered.cache_utilization.find("cache_rejected") != std::string::npos &&
          fixture.requests.size() == 1 &&
          fixture.requests[0] == base13 + "/InRelease",
          "tampered cached InRelease rejected and authenticated metadata re-fetched");

    // Stale and future signed metadata.
    for (const auto& [label, offset, expected_reason] : std::array<std::tuple<const char*, std::int64_t, const char*>, 2>{{
             {"stale", -10LL * 24LL * 3600LL, "repository_metadata_stale"},
             {"future", 3LL * 24LL * 3600LL, "repository_metadata_freshness_invalid"}}}) {
        FixtureFetch stale_fixture;
        const auto stale_inrelease = make_inrelease_text("x86_64", now + offset, packages);
        stale_fixture.bodies[base13 + "/InRelease"] = stale_inrelease;
        stale_fixture.bodies[base13 + "/Packages.gz"] = packages;
        stale_fixture.bodies[base12 + "/InRelease"] = stale_inrelease;
        stale_fixture.bodies[base12 + "/Packages.gz"] = packages;
        ResolverOptions stale_options = repository_options(base, gpgv, gzip);
        stale_options.cache_directory = base / ("resolve-" + std::string(label));
        attach_fixture_fetch(stale_options, stale_fixture);
        const auto stale_result = resolve_standalone_package(context, base / "resolve-data",
                                                              stale_options, {});
        check(!stale_result.available && stale_result.reason == expected_reason,
              std::string(label) + " repository metadata rejected: " + stale_result.reason +
              " " + stale_result.detail);
    }
    // Rollback behind a previously cached signed metadata date.
    {
        const auto rollback_cache = base / "resolve-rollback";
        const auto cached_old = make_inrelease_text("x86_64", now - 8LL * 24LL * 3600LL, packages);
        write_private_fixture(rollback_cache,
            rollback_cache / "repos" / "debian13" / "x86_64" / "InRelease", cached_old);
        FixtureFetch rollback_fixture;
        const auto older = make_inrelease_text("x86_64", now - 9LL * 24LL * 3600LL, packages);
        rollback_fixture.bodies[base13 + "/InRelease"] = older;
        rollback_fixture.bodies[base13 + "/Packages.gz"] = packages;
        ResolverOptions rollback_options = repository_options(base, gpgv, gzip);
        rollback_options.cache_directory = rollback_cache;
        attach_fixture_fetch(rollback_options, rollback_fixture);
        const auto rollback_result = resolve_standalone_package(context, base / "resolve-data",
                                                                rollback_options, {});
        check(!rollback_result.available && rollback_result.reason == "repository_metadata_rollback",
              "rolled-back repository metadata rejected: " + rollback_result.reason);
    }
    // Tampered package index bytes do not match signed InRelease.
    {
        FixtureFetch tampered_fixture;
        std::string modified_packages = packages;
        modified_packages[0] = modified_packages[0] == 'P' ? 'Q' : 'P';
        tampered_fixture.bodies[base13 + "/InRelease"] = inrelease;
        tampered_fixture.bodies[base13 + "/Packages.gz"] = modified_packages;
        tampered_fixture.bodies[base12 + "/InRelease"] = inrelease;
        tampered_fixture.bodies[base12 + "/Packages.gz"] = modified_packages;
        ResolverOptions tampered_options = repository_options(base, gpgv, gzip);
        tampered_options.cache_directory = base / "resolve-tampered-index";
        attach_fixture_fetch(tampered_options, tampered_fixture);
        const auto tampered_result = resolve_standalone_package(context, base / "resolve-data",
                                                                 tampered_options, {});
        check(!tampered_result.available && tampered_result.reason == "repository_packages_invalid",
              "tampered package index rejected: " + tampered_result.reason);
    }
    // Truncated Packages.gz download.
    {
        FixtureFetch truncated_fixture;
        truncated_fixture.truncate_packages = true;
        truncated_fixture.bodies[base13 + "/InRelease"] = inrelease;
        truncated_fixture.bodies[base13 + "/Packages.gz"] = packages;
        truncated_fixture.bodies[base12 + "/InRelease"] = inrelease;
        truncated_fixture.bodies[base12 + "/Packages.gz"] = packages;
        ResolverOptions truncated_options = repository_options(base, gpgv, gzip);
        truncated_options.cache_directory = base / "resolve-truncated";
        attach_fixture_fetch(truncated_options, truncated_fixture);
        const auto truncated_result = resolve_standalone_package(context, base / "resolve-data",
                                                                 truncated_options, {});
        check(!truncated_result.available && truncated_result.reason == "repository_packages_invalid",
              "truncated package index download rejected");
    }
    // Ambiguous package metadata.
    {
        const auto ambiguous_packages = packages_stanza("595.99.02-1", "amd64", package_name,
            415948, package_sha) + "\n" + packages_stanza("595.99.02-1", "amd64",
            package_name, 415949, sha256_text("other"));
        const auto ambiguous_inrelease = make_inrelease_text("x86_64", now, ambiguous_packages);
        FixtureFetch ambiguous_fixture;
        ambiguous_fixture.bodies[base13 + "/InRelease"] = ambiguous_inrelease;
        ambiguous_fixture.bodies[base13 + "/Packages.gz"] = ambiguous_packages;
        ambiguous_fixture.bodies[base12 + "/InRelease"] = ambiguous_inrelease;
        ambiguous_fixture.bodies[base12 + "/Packages.gz"] = ambiguous_packages;
        ResolverOptions ambiguous_options = repository_options(base, gpgv, gzip);
        ambiguous_options.cache_directory = base / "resolve-ambiguous";
        attach_fixture_fetch(ambiguous_options, ambiguous_fixture);
        const auto ambiguous_result = resolve_standalone_package(context, base / "resolve-data",
                                                                 ambiguous_options, {});
        check(!ambiguous_result.available &&
              ambiguous_result.reason == "ambiguous_package_metadata",
              "ambiguous package entries rejected: " + ambiguous_result.reason);
    }
    // Wrong driver version and wrong architecture mapping.
    {
        FixtureFetch other_version_fixture;
        other_version_fixture.bodies[base13 + "/InRelease"] = inrelease;
        other_version_fixture.bodies[base13 + "/Packages.gz"] = packages;
        other_version_fixture.bodies[base12 + "/InRelease"] = inrelease;
        other_version_fixture.bodies[base12 + "/Packages.gz"] = packages;
        ResolverOptions other_options = repository_options(base, gpgv, gzip);
        other_options.cache_directory = base / "resolve-other-version";
        attach_fixture_fetch(other_options, other_version_fixture);
        const auto other = resolve_standalone_package(lite_context("600.00.01"),
            base / "resolve-data", other_options, {});
        check(!other.available && other.reason == "package_version_unavailable" &&
              other_version_fixture.requests.size() == 4,
              "missing exact driver version reported with no adjacent substitution");
    }
    {
        const std::string debian13_missing = packages_stanza("620.70.10-1", "amd64",
            "libnvidia-api1_620.70.10-1_amd64.deb", 415948, sha256_text("newer"));
        const auto debian13_inrelease = make_inrelease_text("x86_64", now, debian13_missing);
        const std::string debian12_packages = packages_stanza("595.99.02-1", "amd64",
            package_name, 415948, package_sha);
        const auto debian12_inrelease = make_inrelease_text("x86_64", now, debian12_packages);
        FixtureFetch fallback_fixture;
        fallback_fixture.bodies[base13 + "/InRelease"] = debian13_inrelease;
        fallback_fixture.bodies[base13 + "/Packages.gz"] = debian13_missing;
        fallback_fixture.bodies[base12 + "/InRelease"] = debian12_inrelease;
        fallback_fixture.bodies[base12 + "/Packages.gz"] = debian12_packages;
        ResolverOptions fallback_repo_options = repository_options(base, gpgv, gzip);
        fallback_repo_options.cache_directory = base / "resolve-debian12-fallback";
        attach_fixture_fetch(fallback_repo_options, fallback_fixture);
        const auto fallback_repo = resolve_standalone_package(context, base / "resolve-data",
                                                               fallback_repo_options, {});
        check(fallback_repo.available && fallback_repo.repository_identity == "debian12/x86_64" &&
              fallback_repo.package_url.rfind(base12 + "/", 0) == 0 &&
              fallback_repo.package_sha256 == package_sha,
              "authenticated Debian 12 repository selected when Debian 13 lacks exact version");
    }
    {
        const std::string arm_packages = packages_stanza("595.99.02-1", "arm64",
            "libnvidia-api1_595.99.02-1_arm64.deb", 398196, package_sha);
        const auto arm_inrelease = make_inrelease_text("sbsa", now, arm_packages);
        const std::string arm_base = "https://developer.download.nvidia.com/compute/cuda/repos/debian13/sbsa";
        FixtureFetch arm_fixture;
        arm_fixture.bodies[arm_base + "/InRelease"] = arm_inrelease;
        arm_fixture.bodies[arm_base + "/Packages.gz"] = arm_packages;
        ResolverOptions arm_options = repository_options(base, gpgv, gzip);
        arm_options.cache_directory = base / "resolve-arm";
        attach_fixture_fetch(arm_options, arm_fixture);
        const auto arm = resolve_standalone_package(lite_context("595.99.02", "aarch64"),
            base / "resolve-data", arm_options, {});
        check(arm.available && arm.repository_identity == "debian13/sbsa" &&
              arm.architecture == "aarch64" &&
              arm.package_filename == "libnvidia-api1_595.99.02-1_arm64.deb",
              "aarch64 maps to sbsa/arm64 package");
    }
    // Package size bound.
    {
        FixtureFetch size_fixture;
        size_fixture.bodies[base13 + "/InRelease"] = inrelease;
        size_fixture.bodies[base13 + "/Packages.gz"] = packages;
        size_fixture.bodies[base12 + "/InRelease"] = inrelease;
        size_fixture.bodies[base12 + "/Packages.gz"] = packages;
        ResolverOptions size_options = repository_options(base, gpgv, gzip);
        size_options.cache_directory = base / "resolve-size";
        size_options.max_deb_package_bytes = 1024;
        attach_fixture_fetch(size_options, size_fixture);
        const auto sized = resolve_standalone_package(context, base / "resolve-data", size_options, {});
        check(!sized.available && sized.reason == "package_size_exceeds_limit",
              "oversized package metadata rejected");
    }
    // Untrusted/expired signatures.
    {
        const auto bad_gpgv = make_fake_gpgv(scripts, "gpgv-untrusted",
            valid_fake_status("9999999999999999999999999999999999999999"), 0);
        ResolverOptions bad_options = repository_options(base, bad_gpgv, gzip);
        bad_options.cache_directory = base / "resolve-untrusted";
        FixtureFetch bad_fixture;
        bad_fixture.bodies[base13 + "/InRelease"] = inrelease;
        bad_fixture.bodies[base13 + "/Packages.gz"] = packages;
        bad_fixture.bodies[base12 + "/InRelease"] = inrelease;
        bad_fixture.bodies[base12 + "/Packages.gz"] = packages;
        attach_fixture_fetch(bad_options, bad_fixture);
        const auto bad = resolve_standalone_package(context, base / "resolve-data", bad_options, {});
        check(!bad.available && bad.reason == "repository_signature_invalid",
              "untrusted repository signing key rejected");
        const auto expired_gpgv = make_fake_gpgv(scripts, "gpgv-expired",
            "[GNUPG:] EXPKEYSIG 1234 Test\n[GNUPG:] ERRSIG 1234 1 8 01 1797367781 9 1234\n", 2);
        ResolverOptions expired_options = repository_options(base, expired_gpgv, gzip);
        expired_options.cache_directory = base / "resolve-expired";
        FixtureFetch expired_fixture;
        expired_fixture.bodies[base13 + "/InRelease"] = inrelease;
        expired_fixture.bodies[base13 + "/Packages.gz"] = packages;
        expired_fixture.bodies[base12 + "/InRelease"] = inrelease;
        expired_fixture.bodies[base12 + "/Packages.gz"] = packages;
        attach_fixture_fetch(expired_options, expired_fixture);
        const auto expired = resolve_standalone_package(context, base / "resolve-data",
                                                        expired_options, {});
        check(!expired.available && expired.reason == "repository_signature_invalid",
              "expired repository signing key rejected");
    }
    // Missing verification dependencies fail closed without fetching.
    {
        ResolverOptions missing_gpgv = repository_options(base, gpgv, gzip);
        missing_gpgv.gpgv_executable = (base / "missing-gpgv").string();
        FixtureFetch missing_fixture;
        attach_fixture_fetch(missing_gpgv, missing_fixture);
        const auto missing = resolve_standalone_package(context, base / "resolve-data",
                                                        missing_gpgv, {});
        check(!missing.available && missing.reason == "verification_helper_unavailable" &&
              missing_fixture.requests.empty(), "missing gpgv fails closed without network");
        ResolverOptions missing_gzip = repository_options(base, gpgv, gzip);
        missing_gzip.gzip_executable = (base / "missing-gzip").string();
        ResolverOptions missing_gzip_copy = missing_gzip;
        FixtureFetch missing_gzip_fixture;
        attach_fixture_fetch(missing_gzip_copy, missing_gzip_fixture);
        const auto missing2 = resolve_standalone_package(context, base / "resolve-data",
                                                         missing_gzip_copy, {});
        check(!missing2.available && missing2.reason == "verification_helper_unavailable" &&
              missing_gzip_fixture.requests.empty(), "missing gzip fails closed without network");
    }
    // Network failure and redirect rejection.
    {
        ResolverOptions failure_options = repository_options(base, gpgv, gzip);
        failure_options.cache_directory = base / "resolve-failure";
        FixtureFetch failure_fixture;
        failure_fixture.fail_all = true;
        attach_fixture_fetch(failure_options, failure_fixture);
        const auto failed = resolve_standalone_package(context, base / "resolve-data",
                                                       failure_options, {});
        check(!failed.available && failed.reason == "repository_download_failed" &&
              failure_fixture.requests.size() == 2, "network failure rejected cleanly");

        ResolverOptions redirect_options = repository_options(base, gpgv, gzip);
        redirect_options.cache_directory = base / "resolve-redirect";
        redirect_options.fetch_override = [&](const FetchRequest& request, FetchResponse& response,
                                              std::string&) {
            write_file(request.output, inrelease, 0600);
            response.effective_url = "https://evil.example.invalid/redirect";
            response.content_length = inrelease.size();
            response.request_attempted = true;
            response.accounting_complete = true;
            response.body_bytes_received = inrelease.size();
            response.header_bytes_received = 0;
            return true;
        };
        const auto redirected = resolve_standalone_package(context, base / "resolve-data",
                                                           redirect_options, {});
        check(!redirected.available &&
              (redirected.reason == "download_redirect_rejected" ||
               (redirected.reason == "repository_download_failed" &&
                redirected.detail.find("redirect") != std::string::npos)),
              "HTTPS redirect outside exact endpoint rejected: " + redirected.reason);
    }
    // Malformed repository metadata.
    {
        FixtureFetch malformed_fixture;
        malformed_fixture.bodies[base13 + "/InRelease"] = "Origin: NVIDIA\nBroken\n";
        malformed_fixture.bodies[base12 + "/InRelease"] = "Origin: NVIDIA\nBroken\n";
        ResolverOptions malformed_options = repository_options(base, gpgv, gzip);
        malformed_options.cache_directory = base / "resolve-malformed";
        attach_fixture_fetch(malformed_options, malformed_fixture);
        const auto malformed = resolve_standalone_package(context, base / "resolve-data",
                                                          malformed_options, {});
        check(!malformed.available && malformed.reason == "repository_metadata_invalid",
              "malformed repository metadata rejected");
    }
}

void online_install_and_fallback_tests(const std::filesystem::path& base,
                                       const std::string& fake_nvapi_path) {
    const auto arch = host_architecture();
    const std::string driver = "595.99.02";
    const auto scripts = base / "online-scripts";
    const auto gpgv = make_fake_gpgv(scripts, "gpgv", valid_fake_status(), 0);
    const auto gzip = make_fake_gzip(scripts);
    const std::string base13 = "https://developer.download.nvidia.com/compute/cuda/repos/debian13/x86_64";
    const std::string base12 = "https://developer.download.nvidia.com/compute/cuda/repos/debian12/x86_64";
    std::string library_bytes;
    if (!fake_nvapi_path.empty()) {
        std::ifstream file(fake_nvapi_path, std::ios::binary);
        check(bool(file), "fake nvapi readable for online test");
        library_bytes.assign(std::istreambuf_iterator<char>(file), {});
    } else {
        library_bytes = make_elf(driver);
    }
    const auto deb = make_deb_package(base / "online-deb", arch, driver,
                                      valid_deb_entries(arch, library_bytes));
    const std::string package_name = deb.package.filename().string();
    const std::string package_bytes = read_fixture_file(deb.package);
    const std::string package_sha = sha256_text(package_bytes);
    const std::string package_arch = arch == "x86_64" ? "amd64" : "arm64";
    const std::string packages = packages_stanza(driver + "-1", package_arch,
        package_name, package_bytes.size(), package_sha, "libc6 (>= 2.34)");
    const auto now = static_cast<std::int64_t>(std::time(nullptr));
    const auto inrelease = make_inrelease_text("x86_64", now, packages);
    const auto package_url = base13 + "/" + package_name;
    const auto cache_root = base / "online-cache";
    ResolverOptions options = repository_options(base, gpgv, gzip);
    options.cache_directory = cache_root;
    options.xz_executable = deb.xz_script.string();
    FixtureFetch fixture;
    fixture.bodies[base13 + "/InRelease"] = inrelease;
    fixture.bodies[base13 + "/Packages.gz"] = packages;
    fixture.bodies[package_url] = package_bytes;
    attach_fixture_fetch(options, fixture);
    const auto context = lite_context(driver, arch);
    const auto data = base / "online-data";
    InstallOptions install_options;
    install_options.resolver = options;
    install_options.allow_run_fallback = false;
    std::vector<std::string> progress;
    const auto installed = install_online(context, data,
        [&](std::string_view step) { progress.push_back(std::string(step)); },
        install_options);
    check(installed.ok && installed.acquisition_method == "official_nvidia_standalone_deb" &&
          installed.package_format == "deb" && installed.package_bytes == package_bytes.size() &&
          installed.repository_identity == "debian13/x86_64" &&
          installed.signing_key_fingerprint == "0123456789ABCDEF0123456789ABCDEF01234567" &&
          installed.repository_metadata_bytes == inrelease.size() + packages.size() &&
          installed.total_network_bytes == inrelease.size() + packages.size() + package_bytes.size() &&
          installed.cache_utilization == "metadata_download+package_download",
          "online lightweight .deb installed with provenance: " + installed.reason + " " + installed.detail);
    check(std::find(progress.begin(), progress.end(), "Downloading package") != progress.end() &&
          std::find(progress.begin(), progress.end(), "Authenticating repository") != progress.end() &&
          std::find(progress.begin(), progress.end(), "Extracting NVAPI") != progress.end(),
          "lightweight acquisition progress states emitted");
    check(std::find_if(fixture.requests.begin(), fixture.requests.end(), [](const std::string& url) {
              return url.find(".run") != std::string::npos;
          }) == fixture.requests.end(), "no .run request during lightweight acquisition");
    const auto manifest_text = read_fixture_file(install_root(data) / "manifest.json");
    check(manifest_text.find("\"acquisition_method\": \"official_nvidia_standalone_deb\"") != std::string::npos &&
          manifest_text.find("\"repository_identity\": \"debian13/x86_64\"") != std::string::npos &&
          manifest_text.find("\"signing_key_fingerprint\": \"0123456789ABCDEF0123456789ABCDEF01234567\"") != std::string::npos &&
          manifest_text.find("\"package_bytes\": " + std::to_string(package_bytes.size())) != std::string::npos &&
          manifest_text.find("\"installation_duration_ms\"") != std::string::npos &&
          manifest_text.find("\"probe\"") != std::string::npos,
          "online .deb manifest records extended provenance");

    fixture.requests.clear();
    const auto repeated = install_online(context, data, {}, install_options);
    check(repeated.ok && repeated.skipped && repeated.state == "already_installed" &&
          repeated.acquisition_method == "official_nvidia_standalone_deb" &&
          fixture.requests.empty(), "existing verified private library skips all downloads");
    fixture.requests.clear();
    const auto status_with_resolver = check_status(context, data, true, true, options);
    check(status_with_resolver.private_verified && status_with_resolver.package_status == "installed" &&
          fixture.requests.empty(), "status check does not download when private library is available");

    // Package cache hit: remove only the private installation, keep the cache.
    std::string remove_error;
    check(remove_private_installation(data, remove_error), "remove online install for cache test");
    fixture.requests.clear();
    const auto cached = install_online(context, data, {}, install_options);
    check(cached.ok && cached.total_network_bytes == 0 &&
          cached.cache_utilization == "metadata_cache_hit+package_cache_hit" &&
          fixture.requests.empty(), "verified metadata and package cache reused without network");

    // Tampered cached package is rejected and re-downloaded.
    const auto cached_package = cache_root / "packages" / (package_sha + ".deb");
    write_file(cached_package, "tampered cached deb", 0600);
    check(remove_private_installation(data, remove_error), "remove for package cache tamper test");
    fixture.requests.clear();
    const auto retry = install_online(context, data, {}, install_options);
    check(retry.ok && retry.cache_utilization.find("package_cache_rejected") != std::string::npos &&
          retry.total_network_bytes == package_bytes.size() &&
          std::find(fixture.requests.begin(), fixture.requests.end(), package_url) != fixture.requests.end(),
          "tampered cached package rejected and re-downloaded");

    // Noninteractive refusal when lightweight package is unavailable.
    const std::string no_package = "Package: unrelated\nVersion: 1.0\nArchitecture: amd64\nDescription: fixture\n";
    const auto unavailable_inrelease = make_inrelease_text("x86_64", now, no_package);
    ResolverOptions unavailable_options = repository_options(base, gpgv, gzip);
    unavailable_options.cache_directory = base / "fallback-cache-refuse";
    FixtureFetch refuse_fixture;
    refuse_fixture.bodies[base13 + "/InRelease"] = unavailable_inrelease;
    refuse_fixture.bodies[base13 + "/Packages.gz"] = no_package;
    refuse_fixture.bodies[base12 + "/InRelease"] = unavailable_inrelease;
    refuse_fixture.bodies[base12 + "/Packages.gz"] = no_package;
    attach_fixture_fetch(unavailable_options, refuse_fixture);
    const auto refuse_data = base / "refuse-data";
    InstallOptions refuse_options;
    refuse_options.resolver = unavailable_options;
    refuse_options.allow_run_fallback = false;
    const auto refused = install_online(context, refuse_data, {}, refuse_options);
    check(!refused.ok && refused.reason == "lightweight_package_unavailable" &&
          refused.detail.find("--advanced-thermal-run-fallback") != std::string::npos &&
          refused.fallback_reason == "package_version_unavailable" &&
          !std::filesystem::exists(install_root(refuse_data) / "manifest.json"),
          "noninteractive install refuses silent large .run fallback");
    check(std::find_if(refuse_fixture.requests.begin(), refuse_fixture.requests.end(),
          [](const std::string& url) { return url.find(".run") != std::string::npos; }) ==
          refuse_fixture.requests.end(), "refusal performed no .run request");

    // Explicit fallback consent downloads checksum + .run and records fallback reason.
    const auto run_fixture = make_package(base / "fallback-run", driver, arch,
        valid_entries(library_bytes));
    const std::string run_name = run_fixture.path.filename().string();
    const std::string run_bytes_text = read_fixture_file(run_fixture.path);
    const std::string run_url = official_package_url(driver, arch);
    const std::string checksum_url = official_checksum_url(driver, arch);
    const std::string checksum_text = run_fixture.sha256 + "  " + run_name + "\n";
    ResolverOptions fallback_options = repository_options(base, gpgv, gzip);
    fallback_options.cache_directory = base / "fallback-cache-consent";
    fallback_options.zstd_executable = (run_fixture.path.parent_path() / "fake-zstd.sh").string();
    FixtureFetch fallback_fixture;
    fallback_fixture.bodies[base13 + "/InRelease"] = unavailable_inrelease;
    fallback_fixture.bodies[base13 + "/Packages.gz"] = no_package;
    fallback_fixture.bodies[base12 + "/InRelease"] = unavailable_inrelease;
    fallback_fixture.bodies[base12 + "/Packages.gz"] = no_package;
    fallback_fixture.bodies[checksum_url] = checksum_text;
    fallback_fixture.bodies[run_url] = run_bytes_text;
    fallback_fixture.head_lengths[run_url] = run_bytes_text.size();
    attach_fixture_fetch(fallback_options, fallback_fixture);
    InstallOptions consent_options;
    consent_options.resolver = fallback_options;
    consent_options.allow_run_fallback = true;
    std::vector<std::string> fallback_progress;
    const auto fallback_data = base / "fallback-data";
    const auto fallback = install_online(context, fallback_data,
        [&](std::string_view step) { fallback_progress.push_back(std::string(step)); },
        consent_options);
    check(fallback.ok && fallback.acquisition_method == "official_nvidia_run_fallback" &&
          fallback.package_format == "run" &&
          fallback.repository_identity == "download.nvidia.com/XFree86" &&
          !fallback.fallback_reason.empty() &&
          fallback.total_network_bytes > run_bytes_text.size() &&
          fallback.cache_utilization == "none",
          "explicit .run fallback installed with reason and provenance: " + fallback.reason + " " + fallback.detail);
    check(std::any_of(fallback_progress.begin(), fallback_progress.end(), [](const std::string& step) {
              return step.find("Large .run fallback explicitly authorized") != std::string::npos;
          }), "explicit .run fallback disclosed expected size");
    check(std::find(fallback_fixture.requests.begin(), fallback_fixture.requests.end(), checksum_url) !=
          fallback_fixture.requests.end() &&
          std::find(fallback_fixture.requests.begin(), fallback_fixture.requests.end(), run_url) !=
          fallback_fixture.requests.end(), "explicit fallback fetched published checksum and .run");
    const auto fallback_manifest = read_fixture_file(install_root(fallback_data) / "manifest.json");
    check(fallback_manifest.find("\"acquisition_method\": \"official_nvidia_run_fallback\"") != std::string::npos &&
          fallback_manifest.find("\"fallback_reason\": \"package_version_unavailable") != std::string::npos,
          "fallback manifest records acquisition method and reason");
}
#endif

#ifndef _WIN32
FakeCommand make_repo_identity_gpgv(const std::filesystem::path& dir, const std::string& name,
                                    const std::string& new_fingerprint,
                                    const std::string& old_fingerprint) {
    std::filesystem::create_directories(dir);
    const auto script = dir / (name + ".sh");
    const std::string text =
        "#!/bin/sh\n"
        "out=''; input=''\n"
        "while [ \"$#\" -gt 0 ]; do\n"
        "  case \"$1\" in\n"
        "    --output) out=\"$2\"; shift 2 ;;\n"
        "    --homedir|--keyring|--status-fd) shift 2 ;;\n"
        "    *) input=\"$1\"; shift ;;\n"
        "  esac\n"
        "done\n"
        "cp \"$input\" \"$out\" || exit 1\n"
        "case \"$input\" in\n"
        "  *debian13*) fpr='" + new_fingerprint + "' ;;\n"
        "  *debian12*) fpr='" + old_fingerprint + "' ;;\n"
        "  *) fpr='" + new_fingerprint + "' ;;\n"
        "esac\n"
        "printf '[GNUPG:] GOODSIG 1234567890ABCDEF Test Repository <test@tst.invalid>\\n'\n"
        "printf '[GNUPG:] VALIDSIG %s 2026-12-16 1797367781 0 4 0 1 8 01 %s\\n' \"$fpr\" \"$fpr\"\n"
        "exit 0\n";
    write_file(script, text, 0700);
    return {script};
}

std::string inrelease_with_valid_until(const std::string& arch, std::int64_t date_epoch,
                                       std::int64_t valid_until_epoch,
                                       const std::string& packages_bytes) {
    std::string text = make_inrelease_text(arch, date_epoch, packages_bytes);
    const auto pos = text.find("SHA256:");
    text.insert(pos, "Valid-Until: " + http_date(valid_until_epoch) + "\n");
    return text;
}

void mocha005_network_failure_tests(const std::filesystem::path& base) {
    const auto scripts = base / "mocha005-network";
    const auto gpgv = make_fake_gpgv(scripts, "gpgv", valid_fake_status(), 0);
    const auto gzip = make_fake_gzip(scripts);
    const auto context = lite_context();
    const auto data = base / "mocha005-data";
    ResolverOptions options = repository_options(base, gpgv, gzip);
    options.use_cache = false;
    const auto curl = scripts / "curl.sh";
    options.curl_executable = curl.string();

    // Controlled helper errors (no DNS or connections), including credentials
    // echoed on stderr. A resolution failure must remain an operator-action
    // failure through status, installation and both fallback consent modes.
    ::unsetenv("https_proxy");
    ::unsetenv("HTTPS_PROXY");
    for (const auto& [exit, reason] : std::vector<std::pair<int, std::string>>{
             {6, "download_dns_failed"}, {5, "download_proxy_dns_failed"},
             {7, "download_proxy_connection_failed"}, {60, "download_tls_failed"},
             {28, "download_timeout"}}) {
        if (exit == 6) ::unsetenv("https_proxy");
        else ::setenv("https_proxy", "http://fixture:fixture-secret@proxy.example:3128", 1);
        write_file(curl, "#!/bin/sh\nprintf '%s\\n' \"$https_proxy\" >&2\nexit " +
                   std::to_string(exit) + "\n", 0700);
        auto resolution = resolve_standalone_package(context, data, options);
        check(!resolution.available && resolution.reason == reason &&
              resolution.detail.find("fixture-secret") == std::string::npos &&
              resolution.network.requests == 2,
              "network classification preserved through repository resolution");
        const auto status = check_status(context, data, false, true, options);
        check(status.package_status == "unavailable" && status.package_status_reason == reason &&
              status.package_status_detail.find("fixture-secret") == std::string::npos,
              "network classification and redaction through installer status");
        InstallOptions io;
        io.resolver = options;
        io.allow_run_fallback = true;
        int calls = 0;
        io.fallback_consent = [&](std::uint64_t, std::string_view, std::string_view) {
            ++calls;
            return true;
        };
        io.prior_network = resolution.network;
        auto result = install_online(context, data, {}, io);
        check(!result.ok && result.reason == reason && calls == 0 &&
              result.network.requests == 4 &&
              result.detail.find("fixture-secret") == std::string::npos &&
              !std::filesystem::exists(install_root(data)),
              "network failure neither probes nor offers large fallback; cumulative accounting retained");
        io.fallback_consent = {};
        io.allow_run_fallback = false;
        result = install_online(context, data, {}, io);
        check(!result.ok && result.reason == reason,
              "noninteractive network failure has specific reason without fallback advice");
    }
    ::setenv("https_proxy", "http://fixture:fixture-secret@proxy.example/invalid", 1);
    auto invalid = resolve_standalone_package(context, data, options);
    check(!invalid.available && invalid.reason == "download_proxy_invalid" &&
          invalid.network.requests == 0 && invalid.detail.find("fixture-secret") == std::string::npos,
          "malformed proxy rejected before network attempt by resolver");
    ::unsetenv("https_proxy");

    // Simulate an authenticated index with no matching package. If DNS fails
    // later during the fallback HEAD or checksum, preserve the cause and stop.
    const auto index = scripts / "Packages.gz";
    const auto inrelease = scripts / "InRelease";
    const std::string no_package =
        "Package: unrelated\nVersion: 1.0\nArchitecture: amd64\nDescription: fixture\n";
    write_file(index, no_package);
    write_file(inrelease, make_inrelease_text("x86_64", std::time(nullptr), no_package));
    for (const bool head_fails : {true, false}) {
        const std::string script =
            "#!/bin/sh\n"
            "while [ \"$#\" -gt 0 ]; do\n"
            "  case \"$1\" in\n"
            "    --dump-header) headers=\"$2\"; shift 2 ;;\n"
            "    --output) body=\"$2\"; shift 2 ;;\n"
            "    https://*) url=\"$1\"; shift ;;\n"
            "    *) shift ;;\n"
            "  esac\n"
            "done\n"
            "case \"$url\" in\n"
            "  */InRelease) file='" + inrelease.string() + "' ;;\n"
            "  */Packages.gz) file='" + index.string() + "' ;;\n"
            "  *.run) " + (head_fails ? std::string("exit 6") :
                std::string("printf 'HTTP/1.1 200 OK\\r\\nContent-Length: 100\\r\\n\\r\\n' > \"$headers\"; exit 0")) + " ;;\n"
            "  *.sha256sum) exit 6 ;;\n"
            "  *) exit 99 ;;\n"
            "esac\n"
            "printf 'HTTP/1.1 200 OK\\r\\nContent-Length: %s\\r\\n\\r\\n' \"$(wc -c < \"$file\")\" > \"$headers\"\n"
            "cat \"$file\" > \"$body\"\n";
        write_file(curl, script, 0700);
        InstallOptions io;
        io.resolver = options;
        int consent_calls = 0;
        io.fallback_consent = [&](std::uint64_t, std::string_view, std::string_view) {
            ++consent_calls;
            return true;
        };
        const auto result = install_online(context, data, {}, io);
        check(!result.ok && result.reason == "download_dns_failed" &&
              result.network.requests == (head_fails ? 5U : 6U) &&
              consent_calls == (head_fails ? 0 : 1) &&
              !std::filesystem::exists(install_root(data)),
              "DNS failure at fallback HEAD/checksum retains cause without archive transfer");
    }
}

void r1_offline_staging_tests(const std::filesystem::path& base,
                              const std::string& fake_nvapi_path) {
    const auto arch = host_architecture();
    const std::string driver = "595.99.02";
    std::string library_bytes;
    if (!fake_nvapi_path.empty()) {
        std::ifstream file(fake_nvapi_path, std::ios::binary);
        check(bool(file), "fake nvapi readable for r1 staging");
        library_bytes.assign(std::istreambuf_iterator<char>(file), {});
    } else {
        library_bytes = make_elf(driver);
    }
    const auto staging_root = base / "r1-tmp";
    std::filesystem::create_directories(staging_root);
    ::chmod(staging_root.c_str(), 0700);
    const auto* old_tmpdir = std::getenv("TMPDIR");
    const std::string old_tmpdir_value = old_tmpdir ? old_tmpdir : "";
    ::setenv("TMPDIR", staging_root.c_str(), 1);
    struct EnvRestore {
        std::string previous;
        ~EnvRestore() {
            if (previous.empty()) ::unsetenv("TMPDIR");
            else ::setenv("TMPDIR", previous.c_str(), 1);
        }
    } restore_tmpdir{old_tmpdir_value};
    auto staging_empty = [&]() {
        std::error_code ec;
        return std::filesystem::is_empty(staging_root, ec) && !ec;
    };

    // Replace the original package after authentication; staged bytes are used.
    const auto source = base / "r1-offline-source.deb";
    const auto fixture = make_deb_package(base / "r1-deb", arch, driver,
                                           valid_deb_entries(arch, library_bytes));
    write_file(source, read_fixture_file(fixture.package), 0600);
    const auto data = base / "r1-offline-data";
    InstallRequest request = deb_request_for(fixture, data, driver, arch);
    request.package_path = source;
    request.expected_sha256 = fixture.sha256;
    for (const int mode : {0620, 0602}) {
        check(::chmod(source.c_str(), mode) == 0, "set untrusted offline permissions");
        const auto rejected = install_verified_package(request);
        check(!rejected.ok && rejected.reason == "package_untrusted" &&
              rejected.detail.find("group/world writable") != std::string::npos &&
              rejected.detail.find("chmod go-w") != std::string::npos &&
              rejected.detail.find("authenticated SHA-256") != std::string::npos,
              "unsafe offline package permissions rejected with actionable guidance");
        check(staging_empty() && !std::filesystem::exists(install_root(data)),
              "untrusted offline package left no staging or installation");
    }
    check(::chmod(source.c_str(), 0600) == 0, "secure offline permissions");
    request.test_after_authentication = [&]() {
        write_file(source, "modified-in-place-after-authentication", 0600);
    };
    const auto installed = install_verified_package(request);
    check(installed.ok && installed.package_sha256 == fixture.sha256,
          "offline package in-place modification after hashing does not affect staged bytes");
    std::string hash_error;
    const auto installed_lib = install_root(data) / "versions" / arch / driver / "libnvidia-api.so.1";
    check(tst::crypto::file_sha256(installed_lib, hash_error) ==
          sha256_text(library_bytes) &&
          installed.library_sha256 == sha256_text(library_bytes),
          "authenticated staged bytes are exactly extracted bytes");
    check(staging_empty(), "private staging removed after successful .deb install");
    std::string remove_error;
    check(remove_private_installation(data, remove_error), "remove r1 .deb install");

    // Replace original package between archive parsing and member extraction.
    const auto source2 = base / "r1-offline-source2.deb";
    write_file(source2, read_fixture_file(fixture.package), 0600);
    const auto data2 = base / "r1-offline-data2";
    InstallRequest request2 = deb_request_for(fixture, data2, driver, arch);
    request2.package_path = source2;
    request2.expected_sha256 = fixture.sha256;
    request2.test_before_extraction = [&]() {
        ::unlink(source2.c_str());
        { const int link_rc = ::symlink("/etc/passwd", source2.c_str()); (void)link_rc; }
    };
    const auto installed2 = install_verified_package(request2);
    check(installed2.ok && installed2.library_sha256 == installed.library_sha256,
          "offline replacement between parsing and extraction is isolated by staging");
    check(staging_empty(), "private staging removed after replacement race test");
    check(remove_private_installation(data2, remove_error), "remove second r1 install");

    // Replace source pathname after secure open; copy continues from the opened fd.
    const auto source3 = base / "r1-offline-source3.deb";
    write_file(source3, read_fixture_file(fixture.package), 0600);
    const auto data3 = base / "r1-offline-data3";
    InstallRequest request3 = deb_request_for(fixture, data3, driver, arch);
    request3.package_path = source3;
    request3.expected_sha256 = fixture.sha256;
    request3.test_after_source_open = [&]() {
        ::unlink(source3.c_str());
        write_file(source3, "not-the-authenticated-package", 0600);
    };
    const auto installed3 = install_verified_package(request3);
    check(installed3.ok && installed3.package_sha256 == fixture.sha256,
          "source replacement after open does not alter staged snapshot");
    check(staging_empty(), "private staging removed after source-open race");
    check(remove_private_installation(data3, remove_error), "remove third r1 install");

    // In-place truncation after open is detected as a truncated source copy.
    const auto source4 = base / "r1-offline-source4.deb";
    write_file(source4, read_fixture_file(fixture.package), 0600);
    InstallRequest request4 = deb_request_for(fixture, base / "r1-offline-data4", driver, arch);
    request4.package_path = source4;
    request4.expected_sha256 = fixture.sha256;
    request4.test_after_source_open = [&]() {
        check(::truncate(source4.c_str(), 0) == 0, "truncate source fixture");
    };
    const auto truncated = install_verified_package(request4);
    check(!truncated.ok && truncated.reason == "package_untrusted" &&
          truncated.detail.find("truncated") != std::string::npos,
          "in-place source truncation during staging rejected");
    check(!std::filesystem::exists(install_root(base / "r1-offline-data4") / "manifest.json"),
          "truncated source published no manifest");
    check(staging_empty(), "private staging removed after truncated source failure");

    // Symlink source is rejected before any staging artifact remains.
    const auto source_link = base / "r1-offline-link.deb";
    check(::symlink(fixture.package.c_str(), source_link.c_str()) == 0, "create symlink fixture");
    InstallRequest request5 = deb_request_for(fixture, base / "r1-offline-data5", driver, arch);
    request5.package_path = source_link;
    request5.expected_sha256 = fixture.sha256;
    const auto link_rejected = install_verified_package(request5);
    check(!link_rejected.ok && link_rejected.reason == "package_untrusted" &&
          link_rejected.detail.find("symlink") != std::string::npos,
          "symlink package path rejected");
    check(staging_empty(), "private staging removed after symlink failure");

    // Truncated package before install fails authentication and cleans up.
    const auto source6 = base / "r1-offline-truncated.deb";
    write_file(source6, read_fixture_file(fixture.package), 0600);
    check(::truncate(source6.c_str(), 32) == 0, "truncate package fixture before install");
    InstallRequest request6 = deb_request_for(fixture, base / "r1-offline-data6", driver, arch);
    request6.package_path = source6;
    request6.expected_sha256 = fixture.sha256;
    const auto pretruncated = install_verified_package(request6);
    check(!pretruncated.ok &&
          (pretruncated.reason == "package_sha256_mismatch" ||
           pretruncated.reason == "package_header_invalid"),
          "truncated offline package rejected");
    check(staging_empty(), "private staging removed after truncated package failure");

    // .run offline staging path also uses immutable staged copy.
    const auto run_fixture = make_package(base / "r1-run", driver, arch, valid_entries(library_bytes));
    const auto run_source = base / "r1-offline-source.run";
    write_file(run_source, read_fixture_file(run_fixture.path), 0600);
    const auto run_request = request_for(run_fixture, base / "r1-run-data", driver, arch,
        run_fixture.path.parent_path() / "fake-zstd.sh");
    InstallRequest run_copy = run_request;
    run_copy.package_path = run_source;
    run_copy.test_before_extraction = [&]() {
        ::unlink(run_source.c_str());
        { const int link_rc = ::symlink("/etc/passwd", run_source.c_str()); (void)link_rc; }
    };
    const auto run_installed = install_verified_package(run_copy);
    check(run_installed.ok && run_installed.package_sha256 == run_fixture.sha256,
          ".run offline replacement race isolated by immutable staged copy");
    check(staging_empty(), "private staging removed after .run staging");

    // Concurrent removal waits for the installer lock instead of racing the
    // private tree and manifest write.
    {
        const auto concurrency_data = base / "r1-concurrent-data";
        InstallRequest concurrent = deb_request_for(fixture, concurrency_data, driver, arch);
        concurrent.package_path = fixture.package;
        std::atomic<bool> extracting{false};
        std::atomic<bool> remove_ok{false};
        std::string concurrent_remove_error;
        std::thread remover([&]() {
            while (!extracting.load()) std::this_thread::sleep_for(std::chrono::milliseconds(2));
            remove_ok.store(remove_private_installation(concurrency_data,
                                                         concurrent_remove_error));
        });
        concurrent.progress = [&](std::string_view step) {
            if (step == "Extracting NVAPI") {
                extracting.store(true);
                std::this_thread::sleep_for(std::chrono::milliseconds(250));
            }
        };
        const auto concurrent_result = install_verified_package(concurrent);
        remover.join();
        check(concurrent_result.ok && remove_ok.load(),
              "concurrent remove waited for installer lock and completed");
        check(!std::filesystem::exists(install_root(concurrency_data)),
              "concurrent removal left no private root after lock ordering");
        check(staging_empty(), "private staging removed after concurrent install/remove");
    }
}

void r1_repository_binding_and_expiry_tests(const std::filesystem::path& base) {
    const auto scripts = base / "r1-binding-scripts";
    const std::string new_fpr = "02182E60104FCDC26EAE1B8597A5D4CB8793F200";
    const std::string old_fpr = "EB693B3035CD5710E231E123A4B469963BF863CC";
    const auto bound_gpgv = make_repo_identity_gpgv(scripts, "bound-gpgv", new_fpr, old_fpr);
    const auto plain_gpgv = make_fake_gpgv(scripts, "plain-gpgv", valid_fake_status(), 0);
    const auto gzip = make_fake_gzip(scripts);
    const std::string base13 = "https://developer.download.nvidia.com/compute/cuda/repos/debian13/x86_64";
    const std::string base12 = "https://developer.download.nvidia.com/compute/cuda/repos/debian12/x86_64";
    const std::string package_name = "libnvidia-api1_595.99.02-1_amd64.deb";
    const std::string package_sha = sha256_text("synthetic-deb-bytes");
    const std::string packages = packages_stanza("595.99.02-1", "amd64", package_name,
                                                 415948, package_sha, "libc6 (>= 2.34)");
    const auto now = static_cast<std::int64_t>(std::time(nullptr));
    const auto inrelease = make_inrelease_text("x86_64", now, packages);
    ResolverOptions options = repository_options(base, bound_gpgv, gzip);
    options.trusted_key_fingerprints.clear(); // use production per-family binding
    options.trusted_keyring = {0x01};
    options.cache_directory = base / "r1-binding-cache";
    FixtureFetch fixture;
    fixture.bodies[base13 + "/InRelease"] = inrelease;
    fixture.bodies[base13 + "/Packages.gz"] = packages;
    attach_fixture_fetch(options, fixture);
    const auto context = lite_context();
    const auto resolved = resolve_standalone_package(context, base / "r1-binding-data", options, {});
    check(resolved.available && resolved.repository_identity == "debian13/x86_64" &&
          resolved.signing_key_fingerprint == new_fpr,
          "Debian 13 repository accepts only rotated signing identity");

    // Debian 13 signed by legacy key (cross-repository substitution) fails.
    const auto wrong13 = make_repo_identity_gpgv(scripts, "wrong13-gpgv", old_fpr, old_fpr);
    ResolverOptions wrong13_options = options;
    wrong13_options.gpgv_executable = wrong13.path.string();
    wrong13_options.cache_directory = base / "r1-wrong13-cache";
    FixtureFetch wrong13_fixture;
    wrong13_fixture.bodies[base13 + "/InRelease"] = inrelease;
    wrong13_fixture.bodies[base13 + "/Packages.gz"] = packages;
    attach_fixture_fetch(wrong13_options, wrong13_fixture);
    const auto wrong13_result = resolve_standalone_package(context, base / "r1-binding-data",
                                                           wrong13_options, {});
    check(!wrong13_result.available && wrong13_result.reason == "repository_signature_invalid" &&
          wrong13_result.network.body_bytes > 0,
          "cross-repository Debian 12 signer on Debian 13 path rejected");

    // Debian 12 signed by rotated key fails; Debian 13 lacking version allows
    // reaching Debian 12 which must still require the legacy identity.
    const auto wrong12 = make_repo_identity_gpgv(scripts, "wrong12-gpgv", new_fpr, new_fpr);
    ResolverOptions wrong12_options = options;
    wrong12_options.gpgv_executable = wrong12.path.string();
    wrong12_options.cache_directory = base / "r1-wrong12-cache";
    const std::string missing = packages_stanza("620.70.10-1", "amd64",
        "libnvidia-api1_620.70.10-1_amd64.deb", 415948, sha256_text("newer"));
    const auto missing_inrelease = make_inrelease_text("x86_64", now, missing);
    FixtureFetch wrong12_fixture;
    wrong12_fixture.bodies[base13 + "/InRelease"] = missing_inrelease;
    wrong12_fixture.bodies[base13 + "/Packages.gz"] = missing;
    wrong12_fixture.bodies[base12 + "/InRelease"] = inrelease;
    wrong12_fixture.bodies[base12 + "/Packages.gz"] = packages;
    attach_fixture_fetch(wrong12_options, wrong12_fixture);
    const auto wrong12_result = resolve_standalone_package(context, base / "r1-binding-data",
                                                           wrong12_options, {});
    check(!wrong12_result.available && wrong12_result.reason == "repository_signature_invalid",
          "rotated Debian 13 signer on Debian 12 path rejected");

    // Debian 13 authenticated but lacks version; Debian 12 succeeds with legacy key.
    ResolverOptions fallback_options = options;
    fallback_options.cache_directory = base / "r1-binding-fallback-cache";
    const std::string old_inrelease = make_inrelease_text("x86_64", now, packages);
    FixtureFetch fallback_fixture;
    fallback_fixture.bodies[base13 + "/InRelease"] = missing_inrelease;
    fallback_fixture.bodies[base13 + "/Packages.gz"] = missing;
    fallback_fixture.bodies[base12 + "/InRelease"] = old_inrelease;
    fallback_fixture.bodies[base12 + "/Packages.gz"] = packages;
    attach_fixture_fetch(fallback_options, fallback_fixture);
    const auto fallback = resolve_standalone_package(context, base / "r1-binding-data",
                                                     fallback_options, {});
    check(fallback.available && fallback.repository_identity == "debian12/x86_64" &&
          fallback.signing_key_fingerprint == old_fpr,
          "Debian 12 repository uses legacy signing identity after authenticated miss");

    // Valid-Until is honored when present.
    const auto expired_inrelease = inrelease_with_valid_until("x86_64", now - 7200,
                                                              now - 3600, packages);
    ResolverOptions expired_options = options;
    expired_options.cache_directory = base / "r1-expired-cache";
    FixtureFetch expired_fixture;
    expired_fixture.bodies[base13 + "/InRelease"] = expired_inrelease;
    expired_fixture.bodies[base13 + "/Packages.gz"] = packages;
    expired_fixture.bodies[base12 + "/InRelease"] = expired_inrelease;
    expired_fixture.bodies[base12 + "/Packages.gz"] = packages;
    attach_fixture_fetch(expired_options, expired_fixture);
    const auto expired_result = resolve_standalone_package(context, base / "r1-binding-data",
                                                           expired_options, {});
    check(!expired_result.available && expired_result.reason == "repository_metadata_expired",
          "expired signed Valid-Until metadata rejected");

    // Rollback state survives a missing/tampered InRelease cache: older signed
    // metadata within the freshness window is rejected against Metadata-Date.
    {
        const auto state_cache = base / "r1-state-rollback-cache";
        const auto repo_cache = state_cache / "repos" / "debian13" / "x86_64";
        write_private_fixture(state_cache, repo_cache / "Metadata-Date",
                              std::to_string(now) + "\n");
        const auto older_signed_but_fresh = make_inrelease_text("x86_64", now - 3600, packages);
        ResolverOptions state_options = repository_options(base, bound_gpgv, gzip);
        state_options.trusted_key_fingerprints.clear();
        state_options.trusted_keyring = {0x01};
        state_options.cache_directory = state_cache;
        FixtureFetch state_fixture;
        state_fixture.bodies[base13 + "/InRelease"] = older_signed_but_fresh;
        state_fixture.bodies[base13 + "/Packages.gz"] = packages;
        attach_fixture_fetch(state_options, state_fixture);
        const auto replay = resolve_standalone_package(context, base / "r1-binding-data",
                                                       state_options, {});
        check(!replay.available && replay.reason == "repository_metadata_rollback",
              "fresh-window metadata replay rejected against cached rollback state");
        check(!std::filesystem::exists(repo_cache / "InRelease"),
              "rejected replay did not populate InRelease cache");
    }

    // Concurrent cache update: a newer signed cache entry must not be overwritten
    // by an older in-flight fetch.
    const auto concurrent_cache = base / "r1-concurrent-cache";
    ResolverOptions concurrent_options = repository_options(base, plain_gpgv, gzip);
    concurrent_options.cache_directory = concurrent_cache;
    const auto older_inrelease = make_inrelease_text("x86_64", now - 600, packages);
    const auto newer_inrelease = make_inrelease_text("x86_64", now, packages);
    const auto newer_state = std::to_string(now) + "\n";
    FixtureFetch concurrent_fixture;
    concurrent_fixture.bodies[base13 + "/InRelease"] = older_inrelease;
    concurrent_fixture.bodies[base13 + "/Packages.gz"] = packages;
    attach_fixture_fetch(concurrent_options, concurrent_fixture);
    concurrent_options.fetch_override = [&](const FetchRequest& request, FetchResponse& response,
                                            std::string& error) {
        concurrent_fixture.requests.push_back(request.url);
        response.request_attempted = true;
        response.accounting_complete = true;
        if (request.url == base13 + "/InRelease") {
            const auto repo_dir = concurrent_cache / "repos" / "debian13" / "x86_64";
            write_private_fixture(concurrent_cache, repo_dir / "InRelease", newer_inrelease);
            write_private_fixture(concurrent_cache, repo_dir / "Metadata-Date", newer_state);
            const auto body = older_inrelease;
            write_file(request.output, body, 0600);
            response.effective_url = request.url;
            response.content_length = body.size();
            response.body_bytes_received = body.size();
            response.header_bytes_received = 0;
            return true;
        }
        const auto it = concurrent_fixture.bodies.find(request.url);
        if (it == concurrent_fixture.bodies.end()) { error = "not found"; return false; }
        write_file(request.output, it->second, 0600);
        response.effective_url = request.url;
        response.content_length = it->second.size();
        response.body_bytes_received = it->second.size();
        response.header_bytes_received = 0;
        return true;
    };
    const auto concurrent = resolve_standalone_package(context, base / "r1-binding-data",
                                                       concurrent_options, {});
    check(!concurrent.available && concurrent.reason == "repository_metadata_rollback",
          "concurrent newer cache update rejects older fetched metadata");
    check(read_fixture_file(concurrent_cache / "repos" / "debian13" / "x86_64" / "InRelease") ==
          newer_inrelease, "concurrent cache update preserved newer signed metadata");

    // Trusted helper resolution rejects a tool whose parent directory is
    // group/world writable, before any network request occurs.
    {
        const auto world_dir = base / "r1-world-writable";
        const auto world_gpgv = world_dir / "gpgv.sh";
        write_file(world_gpgv, read_fixture_file(plain_gpgv.path), 0700);
        check(::chmod(world_dir.c_str(), 0777) == 0, "chmod world-writable fixture dir");
        ResolverOptions world_options = repository_options(base, plain_gpgv, gzip);
        world_options.gpgv_executable = world_gpgv.string();
        world_options.cache_directory = base / "r1-world-cache";
        FixtureFetch world_fixture;
        world_fixture.bodies[base13 + "/InRelease"] = inrelease;
        world_fixture.bodies[base13 + "/Packages.gz"] = packages;
        attach_fixture_fetch(world_options, world_fixture);
        const auto world_result = resolve_standalone_package(context, base / "r1-binding-data",
                                                             world_options, {});
        check(!world_result.available &&
              world_result.reason == "verification_helper_unavailable" &&
              world_fixture.requests.empty(),
              "helper under world-writable ancestor rejected without network");
    }
}

void r1_accounting_tests(const std::filesystem::path& base,
                         const std::string& fake_nvapi_path) {
    const auto scripts = base / "r1-accounting-scripts";
    const auto gpgv = make_fake_gpgv(scripts, "gpgv", valid_fake_status(), 0);
    const auto gzip = make_fake_gzip(scripts);
    const std::string base13 = "https://developer.download.nvidia.com/compute/cuda/repos/debian13/x86_64";
    const std::string base12 = "https://developer.download.nvidia.com/compute/cuda/repos/debian12/x86_64";
    const std::string package_name = "libnvidia-api1_595.99.02-1_amd64.deb";
    const std::string package_sha = sha256_text("synthetic-deb-bytes");
    const std::string packages13 = packages_stanza("595.99.02-1", "amd64", package_name,
                                                   415948, package_sha, "libc6 (>= 2.34)");
    const std::string packages12 = packages_stanza("595.99.02-1", "amd64", package_name,
                                                   415948, package_sha, "libc6 (>= 2.34)")
        + "\nDescription-extra: debian12\n";
    const auto now = static_cast<std::int64_t>(std::time(nullptr));
    const auto inrelease13 = make_inrelease_text("x86_64", now, packages13);
    const auto inrelease12 = make_inrelease_text("x86_64", now, packages12);
    const auto context = lite_context();

    // First repository transfer interrupted with measurable partial bytes; second succeeds.
    {
        ResolverOptions options = repository_options(base, gpgv, gzip);
        options.cache_directory = base / "r1-accounting-partial-cache";
        FixtureFetch fixture;
        fixture.failed_partial_bodies[base13 + "/InRelease"] = 123;
        fixture.failed_partial_headers[base13 + "/InRelease"] = 45;
        fixture.bodies[base12 + "/InRelease"] = inrelease12;
        fixture.bodies[base12 + "/Packages.gz"] = packages12;
        attach_fixture_fetch(options, fixture);
        const auto resolved = resolve_standalone_package(context, base / "r1-accounting-data",
                                                          options, {});
        const auto expected_success = inrelease12.size() + packages12.size();
        check(resolved.available && resolved.repository_identity == "debian12/x86_64" &&
              resolved.network.body_bytes == 123 + expected_success &&
              resolved.network.header_bytes == 45 &&
              resolved.network.transport_bytes() == 123 + expected_success + 45 &&
              resolved.network.failed_attempt_bytes >= 123 + 45 &&
              resolved.network.requests == 3 && resolved.network.complete,
              "failed first repository attempt bytes included in aggregate accounting");
        check(resolved.metadata_network_bytes == resolved.network.metadata_body_bytes,
              "metadata network bytes aggregate all metadata attempts");
        check(resolved.repository_metadata_bytes == expected_success,
              "selected repository metadata overhead remains separately identified");
    }
    // First authenticated repo lacks version; second succeeds; both metadata bodies counted.
    {
        ResolverOptions options = repository_options(base, gpgv, gzip);
        options.cache_directory = base / "r1-accounting-miss-cache";
        const std::string missing = packages_stanza("620.70.10-1", "amd64",
            "libnvidia-api1_620.70.10-1_amd64.deb", 415948, sha256_text("newer"));
        const auto missing_inrelease = make_inrelease_text("x86_64", now, missing);
        FixtureFetch fixture;
        fixture.bodies[base13 + "/InRelease"] = missing_inrelease;
        fixture.bodies[base13 + "/Packages.gz"] = missing;
        fixture.bodies[base12 + "/InRelease"] = inrelease12;
        fixture.bodies[base12 + "/Packages.gz"] = packages12;
        attach_fixture_fetch(options, fixture);
        const auto resolved = resolve_standalone_package(context, base / "r1-accounting-data",
                                                          options, {});
        const auto expected_selected = inrelease12.size() + packages12.size();
        const auto expected_all = missing_inrelease.size() + missing.size() + expected_selected;
        check(resolved.available && resolved.repository_identity == "debian12/x86_64" &&
              resolved.repository_metadata_bytes == expected_selected &&
              resolved.metadata_network_bytes == expected_all &&
              resolved.total_network_bytes == expected_all &&
              resolved.network.cache_write_bytes ==
                  expected_all + 2 * (std::to_string(now).size() + 1),
              "authenticated miss accounted in aggregate metadata bytes");
    }

    // Full lightweight install accounting, cache distinction, partial cache hit,
    // failed package transfer, and fallback accounting.
    const auto arch = host_architecture();
    const std::string driver = "595.99.02";
    std::string library_bytes;
    if (!fake_nvapi_path.empty()) {
        std::ifstream file(fake_nvapi_path, std::ios::binary);
        check(bool(file), "fake nvapi readable for accounting");
        library_bytes.assign(std::istreambuf_iterator<char>(file), {});
    } else {
        library_bytes = make_elf(driver);
    }
    const auto deb = make_deb_package(base / "r1-accounting-deb", arch, driver,
                                      valid_deb_entries(arch, library_bytes));
    const std::string deb_name = deb.package.filename().string();
    const std::string deb_bytes = read_fixture_file(deb.package);
    const std::string deb_sha = sha256_text(deb_bytes);
    const std::string package_arch = arch == "x86_64" ? "amd64" : "arm64";
    const std::string packages = packages_stanza(driver + "-1", package_arch,
        deb_name, deb_bytes.size(), deb_sha, "libc6 (>= 2.34)");
    const auto inrelease = make_inrelease_text("x86_64", now, packages);
    const auto package_url = base13 + "/" + deb_name;
    ResolverOptions options = repository_options(base, gpgv, gzip);
    options.cache_directory = base / "r1-accounting-online-cache";
    options.xz_executable = deb.xz_script.string();
    FixtureFetch fixture;
    fixture.bodies[base13 + "/InRelease"] = inrelease;
    fixture.bodies[base13 + "/Packages.gz"] = packages;
    fixture.bodies[package_url] = deb_bytes;
    attach_fixture_fetch(options, fixture);
    const auto data = base / "r1-accounting-online-data";
    InstallOptions install_options;
    install_options.resolver = options;
    const auto installed = install_online(context, data, {}, install_options);
    const auto metadata_body = inrelease.size() + packages.size();
    check(installed.ok && installed.network.body_bytes == metadata_body + deb_bytes.size() &&
          installed.network.header_bytes == 0 &&
          installed.network.transport_bytes() == metadata_body + deb_bytes.size() &&
          installed.network.application_payload_bytes == deb_bytes.size() &&
          installed.network.overhead_bytes() == metadata_body &&
          installed.network.failed_attempt_bytes == 0 &&
          installed.network.requests == 3 && installed.network.complete &&
          installed.network.cache_write_bytes ==
              inrelease.size() + std::to_string(now).size() + 1 + packages.size() + deb_bytes.size(),
          "fresh lightweight install distinguishes payload and overhead accounting: " + installed.detail);
    check(installed.total_network_bytes == metadata_body + deb_bytes.size() &&
          installed.application_payload_bytes == deb_bytes.size() &&
          installed.network_transport_bytes == metadata_body + deb_bytes.size() &&
          installed.transport_overhead_bytes == metadata_body &&
          installed.network_accounting_complete && installed.network_accounting_present,
          "fresh lightweight install manifest provenance accounting consistent");
    // Existing installation skip: historical scalar provenance preserved while
    // current invocation accounting is zero.
    fixture.requests.clear();
    const auto repeated = install_online(context, data, {}, install_options);
    check(repeated.ok && repeated.skipped &&
          repeated.total_network_bytes == metadata_body + deb_bytes.size() &&
          repeated.application_payload_bytes == deb_bytes.size() &&
          repeated.network.body_bytes == 0 && repeated.network.requests == 0 &&
          repeated.network.complete && fixture.requests.empty(),
          "skip invocation separates historical installation provenance from current network");
    std::string remove_error;
    check(remove_private_installation(data, remove_error), "remove accounting install");
    // Full cache hit: zero network, cache reads recorded, application payload 0.
    fixture.requests.clear();
    const auto cache_hit = install_online(context, data, {}, install_options);
    check(cache_hit.ok && cache_hit.network.requests == 0 &&
          cache_hit.network.body_bytes == 0 && cache_hit.network.header_bytes == 0 &&
          cache_hit.network.application_payload_bytes == 0 &&
          cache_hit.network.cache_read_bytes ==
              inrelease.size() + std::to_string(now).size() + 1 + packages.size() + deb_bytes.size() &&
          cache_hit.network.cache_write_bytes == 0 &&
          cache_hit.total_network_bytes == 0 && fixture.requests.empty(),
          "cache-only acquisition reports zero network and cache reads separately");
    check(remove_private_installation(data, remove_error), "remove cache-hit install");
    // Partial cache hit (tampered package cache): metadata cached, package fetched.
    write_file(options.cache_directory / "packages" / (deb_sha + ".deb"), "tampered", 0600);
    fixture.requests.clear();
    const auto partial = install_online(context, data, {}, install_options);
    check(partial.ok && partial.network.metadata_body_bytes == 0 &&
          partial.network.package_body_bytes == deb_bytes.size() &&
          partial.network.application_payload_bytes == deb_bytes.size() &&
          partial.network.body_bytes == deb_bytes.size() &&
          partial.network.cache_read_bytes > 0 &&
          partial.network.failed_attempt_bytes == 0 &&
          partial.cache_utilization.find("package_cache_rejected") != std::string::npos,
          "partial cache hit accounts only package transfer separately");
    check(remove_private_installation(data, remove_error), "remove partial-cache install");

    // Failed/interrupted package transfer accounting (measurable partial bytes).
    {
        ResolverOptions fail_options = repository_options(base, gpgv, gzip);
        fail_options.cache_directory = base / "r1-accounting-fail-cache";
        FixtureFetch fail_fixture;
        fail_fixture.bodies[base13 + "/InRelease"] = inrelease;
        fail_fixture.bodies[base13 + "/Packages.gz"] = packages;
        fail_fixture.failed_partial_bodies[package_url] = 777;
        fail_fixture.failed_partial_headers[package_url] = 33;
        attach_fixture_fetch(fail_options, fail_fixture);
        InstallOptions fail_install_options;
        fail_install_options.resolver = fail_options;
        const auto failed = install_online(context, base / "r1-accounting-fail-data", {},
                                           fail_install_options);
        check(!failed.ok && failed.reason == "download_failed" &&
              failed.network.body_bytes == metadata_body + 777 &&
              failed.network.header_bytes == 33 &&
              failed.network.failed_attempt_bytes >= 777 + 33 &&
              failed.network.application_payload_bytes == 0 &&
              failed.network.requests == 3 && failed.network.complete,
              "failed package download partial bytes included in accounting");
    }
    // Incomplete lower-bound flag propagates when transfer was killed.
    {
        ResolverOptions incomplete_options = repository_options(base, gpgv, gzip);
        incomplete_options.cache_directory = base / "r1-accounting-incomplete-cache";
        FixtureFetch incomplete_fixture;
        incomplete_fixture.bodies[base13 + "/InRelease"] = inrelease;
        incomplete_fixture.bodies[base13 + "/Packages.gz"] = packages;
        incomplete_fixture.failed_partial_bodies[package_url] = 400;
        incomplete_fixture.incomplete_accounting[package_url] = true;
        attach_fixture_fetch(incomplete_options, incomplete_fixture);
        InstallOptions incomplete_install_options;
        incomplete_install_options.resolver = incomplete_options;
        const auto incomplete = install_online(context, base / "r1-accounting-incomplete-data", {},
                                               incomplete_install_options);
        check(!incomplete.ok && !incomplete.network.complete &&
              !incomplete.network_accounting_complete &&
              incomplete.network.body_bytes == metadata_body + 400,
              "incomplete observation is marked incomplete rather than exact total");
    }
    // Explicit fallback accounting includes metadata attempts, HEAD, checksum, run.
    {
        const std::string no_package = "Package: unrelated\nVersion: 1.0\nArchitecture: amd64\nDescription: fixture\n";
        const auto unavailable_inrelease = make_inrelease_text("x86_64", now, no_package);
        const auto run_fixture = make_package(base / "r1-accounting-run", driver, arch,
            valid_entries(library_bytes));
        const std::string run_name = run_fixture.path.filename().string();
        const std::string run_bytes_text = read_fixture_file(run_fixture.path);
        const std::string run_url = official_package_url(driver, arch);
        const std::string checksum_url = official_checksum_url(driver, arch);
        const std::string checksum_text = run_fixture.sha256 + "  " + run_name + "\n";
        ResolverOptions fallback_options = repository_options(base, gpgv, gzip);
        fallback_options.cache_directory = base / "r1-accounting-fallback-cache";
        fallback_options.zstd_executable =
            (run_fixture.path.parent_path() / "fake-zstd.sh").string();
        FixtureFetch fallback_fixture;
        fallback_fixture.bodies[base13 + "/InRelease"] = unavailable_inrelease;
        fallback_fixture.bodies[base13 + "/Packages.gz"] = no_package;
        fallback_fixture.bodies[base12 + "/InRelease"] = unavailable_inrelease;
        fallback_fixture.bodies[base12 + "/Packages.gz"] = no_package;
        fallback_fixture.bodies[checksum_url] = checksum_text;
        fallback_fixture.bodies[run_url] = run_bytes_text;
        fallback_fixture.head_lengths[run_url] = run_bytes_text.size();
        attach_fixture_fetch(fallback_options, fallback_fixture);
        InstallOptions consent_options;
        consent_options.resolver = fallback_options;
        consent_options.allow_run_fallback = true;
        const auto fallback = install_online(context, base / "r1-accounting-fallback-data", {},
                                             consent_options);
        const auto metadata_total = 2 * (unavailable_inrelease.size() + no_package.size());
        const auto expected_body = metadata_total + checksum_text.size() + run_bytes_text.size();
        check(fallback.ok && fallback.network.body_bytes == expected_body &&
              fallback.network.metadata_body_bytes == metadata_total &&
              fallback.network.application_payload_bytes == run_bytes_text.size() &&
              fallback.network.overhead_bytes() ==
                  fallback.network.transport_bytes() - run_bytes_text.size() &&
              fallback.network.requests == 7 && fallback.network.complete,
              "explicit .run fallback accounting includes metadata, size probe, checksum and run");
        check(fallback.total_network_bytes == expected_body &&
              fallback.application_payload_bytes == run_bytes_text.size(),
              "fallback manifest separates application payload from transport overhead");
    }
}

struct BoundedRejection {
    bool finished = false;
    int exit_code = -1;
    std::string reason;
    std::string detail;
};

BoundedRejection run_bounded_install_rejection(const InstallRequest& request,
                                               const std::filesystem::path& result_path) {
    BoundedRejection out;
    const pid_t pid = ::fork();
    check(pid >= 0, "fork bounded rejection probe");
    if (pid == 0) {
        const auto result = install_verified_package(request);
        const std::string payload = result.reason + "\n" + result.detail;
        const int fd = ::open(result_path.c_str(),
                              O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
        if (fd >= 0) {
            std::size_t offset = 0;
            while (offset < payload.size()) {
                const auto n = ::write(fd, payload.data() + offset, payload.size() - offset);
                if (n <= 0) break;
                offset += static_cast<std::size_t>(n);
            }
            ::close(fd);
        }
        ::_exit(!result.ok && result.reason == "package_untrusted" ? 0 : 1);
    }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    int status = 0;
    for (;;) {
        const pid_t waited = ::waitpid(pid, &status, WNOHANG);
        if (waited == pid) {
            out.finished = true;
            out.exit_code = WIFEXITED(status) ? WEXITSTATUS(status) : 128;
            break;
        }
        if (waited < 0) break;
        if (std::chrono::steady_clock::now() >= deadline) {
            ::kill(pid, SIGKILL);
            ::waitpid(pid, &status, 0);
            out.finished = false;
            break;
        }
        ::usleep(10000);
    }
    std::ifstream file(result_path, std::ios::binary);
    const std::string text((std::istreambuf_iterator<char>(file)),
                           std::istreambuf_iterator<char>());
    const auto newline = text.find('\n');
    out.reason = text.substr(0, newline);
    out.detail = newline == std::string::npos ? std::string{} : text.substr(newline + 1);
    return out;
}

void r2_offline_special_file_tests(const std::filesystem::path& base,
                                   const std::string& fake_nvapi_path) {
    const auto arch = host_architecture();
    const std::string driver = "595.99.02";
    const auto staging_root = base / "r2-special-tmp";
    std::filesystem::create_directories(staging_root);
    ::chmod(staging_root.c_str(), 0700);
    const auto* old_tmpdir = std::getenv("TMPDIR");
    const std::string old_tmpdir_value = old_tmpdir ? old_tmpdir : "";
    ::setenv("TMPDIR", staging_root.c_str(), 1);
    struct EnvRestore {
        std::string previous;
        ~EnvRestore() {
            if (previous.empty()) ::unsetenv("TMPDIR");
            else ::setenv("TMPDIR", previous.c_str(), 1);
        }
    } restore_tmpdir{old_tmpdir_value};
    auto staging_empty = [&]() {
        std::error_code ec;
        return std::filesystem::is_empty(staging_root, ec) && !ec;
    };
    auto expect_rejected = [&](const std::filesystem::path& source, const char* label,
                               const char* detail_fragment) {
        InstallRequest request;
        request.package_path = source;
        request.expected_sha256 = std::string(64, '0');
        request.driver_version = driver;
        request.driver_stack = "conventional_nvidia";
        request.architecture = arch;
        request.data_directory = base / (std::string("r2-special-data-") + label);
        const auto result_path = base / (std::string("r2-special-result-") + label);
        const auto outcome = run_bounded_install_rejection(request, result_path);
        check(outcome.finished, std::string(label) + ": rejection did not complete within bound");
        check(outcome.exit_code == 0 && outcome.reason == "package_untrusted",
              std::string(label) + ": expected package_untrusted, got " + outcome.reason +
              " (" + outcome.detail + ")");
        if (detail_fragment && *detail_fragment) {
            check(outcome.detail.find(detail_fragment) != std::string::npos,
                  std::string(label) + ": expected detail '" + detail_fragment +
                  "', got '" + outcome.detail + "'");
        }
        check(!std::filesystem::exists(install_root(request.data_directory) / "manifest.json"),
              std::string(label) + ": rejection published a manifest");
        check(staging_empty(), std::string(label) + ": rejection left staging artifacts");
    };

    const auto fifo_no_writer = base / "r2-special-fifo-nowriter";
    check(::mkfifo(fifo_no_writer.c_str(), 0600) == 0, "create FIFO without writer");
    expect_rejected(fifo_no_writer, "fifo-nowriter", "not a regular file");

    const auto fifo_writer = base / "r2-special-fifo-writer";
    check(::mkfifo(fifo_writer.c_str(), 0600) == 0, "create FIFO with writer");
    const int writer_fd = ::open(fifo_writer.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC);
    check(writer_fd >= 0, "open FIFO writer");
    const char marker[] = "KEEP";
    check(::write(writer_fd, marker, sizeof(marker) - 1) == static_cast<ssize_t>(sizeof(marker) - 1),
          "write FIFO marker");
    expect_rejected(fifo_writer, "fifo-writer", "not a regular file");
    std::array<char, 8> left{};
    const auto read_back = ::read(writer_fd, left.data(), sizeof(marker) - 1);
    check(read_back == static_cast<ssize_t>(sizeof(marker) - 1) &&
          std::string_view(left.data(), static_cast<std::size_t>(read_back)) == "KEEP",
          "rejected FIFO source content was not consumed");
    ::close(writer_fd);

    const auto socket_path = base / "r2-special.sock";
    const int socket_fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    check(socket_fd >= 0, "create unix socket fixture");
    struct sockaddr_un address {};
    address.sun_family = AF_UNIX;
    check(socket_path.string().size() < sizeof(address.sun_path), "socket path fits sockaddr_un");
    std::strncpy(address.sun_path, socket_path.c_str(), sizeof(address.sun_path) - 1);
    check(::bind(socket_fd, reinterpret_cast<const struct sockaddr*>(&address),
                 sizeof(address)) == 0, "bind unix socket fixture");
    expect_rejected(socket_path, "unix-socket", "");
    ::close(socket_fd);

    const auto directory_path = base / "r2-special-directory";
    std::filesystem::create_directories(directory_path);
    ::chmod(directory_path.c_str(), 0700);
    expect_rejected(directory_path, "directory", "not a regular file");

    const auto symlink_target = base / "r2-special-target";
    write_file(symlink_target, "regular target", 0600);
    const auto symlink_path = base / "r2-special-link";
    check(::symlink(symlink_target.c_str(), symlink_path.c_str()) == 0, "create symlink fixture");
    expect_rejected(symlink_path, "symlink", "symlink");

    std::string library_bytes;
    if (!fake_nvapi_path.empty()) {
        std::ifstream file(fake_nvapi_path, std::ios::binary);
        check(bool(file), "fake nvapi readable for r2 special tests");
        library_bytes.assign(std::istreambuf_iterator<char>(file), {});
    } else {
        library_bytes = make_elf(driver);
    }
    const auto deb = make_deb_package(base / "r2-special-deb", arch, driver,
                                      valid_deb_entries(arch, library_bytes));
    const auto deb_data = base / "r2-special-deb-data";
    auto deb_request = deb_request_for(deb, deb_data, driver, arch);
    const auto deb_installed = install_verified_package(deb_request);
    check(deb_installed.ok && deb_installed.acquisition_method == "offline_deb",
          "authenticated offline .deb still installs");
    check(staging_empty(), "authenticated .deb staging cleanup");
    std::string remove_error;
    check(remove_private_installation(deb_data, remove_error), "remove r2 special .deb install");

    const auto run = make_package(base / "r2-special-run", driver, arch,
                                  valid_entries(library_bytes));
    const auto run_data = base / "r2-special-run-data";
    auto run_request = request_for(run, run_data, driver, arch,
                                   run.path.parent_path() / "fake-zstd.sh");
    const auto run_installed = install_verified_package(run_request);
    check(run_installed.ok && run_installed.acquisition_method == "offline_run",
          "authenticated offline .run still installs");
    check(staging_empty(), "authenticated .run staging cleanup");
    check(remove_private_installation(run_data, remove_error), "remove r2 special .run install");
}

bool cache_lock_held_and_same(const std::filesystem::path& lock_path,
                              const struct stat& expected) {
    const int fd = ::open(lock_path.c_str(), O_RDWR | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return false;
    struct stat st {};
    const bool same = ::fstat(fd, &st) == 0 &&
        st.st_dev == expected.st_dev && st.st_ino == expected.st_ino;
    bool would_block = true;
    if (::flock(fd, LOCK_EX | LOCK_NB) == 0) {
        would_block = false;
        ::flock(fd, LOCK_UN);
    }
    ::close(fd);
    return same && would_block;
}

void r2_cache_removal_tests(const std::filesystem::path& base,
                            const std::string& fake_nvapi_path) {
    const auto arch = host_architecture();
    const std::string driver = "595.99.02";
    const std::string old_driver = "595.98.01";
    const auto scripts = base / "r2-cache-scripts";
    const auto gpgv = make_fake_gpgv(scripts, "gpgv", valid_fake_status(), 0);
    const auto gzip = make_fake_gzip(scripts);
    const std::string base13 = "https://developer.download.nvidia.com/compute/cuda/repos/debian13/x86_64";
    const std::string base12 = "https://developer.download.nvidia.com/compute/cuda/repos/debian12/x86_64";
    std::string library_bytes;
    if (!fake_nvapi_path.empty()) {
        std::ifstream file(fake_nvapi_path, std::ios::binary);
        check(bool(file), "fake nvapi readable for r2 cache tests");
        library_bytes.assign(std::istreambuf_iterator<char>(file), {});
    } else {
        library_bytes = make_elf(driver);
    }
    const auto deb = make_deb_package(base / "r2-cache-deb", arch, driver,
                                      valid_deb_entries(arch, library_bytes));
    const std::string deb_name = deb.package.filename().string();
    const std::string deb_bytes = read_fixture_file(deb.package);
    const std::string deb_sha = sha256_text(deb_bytes);
    const std::string package_arch = arch == "x86_64" ? "amd64" : "arm64";
    const std::string packages = packages_stanza(driver + "-1", package_arch,
        deb_name, deb_bytes.size(), deb_sha, "libc6 (>= 2.34)");
    const auto now = static_cast<std::int64_t>(std::time(nullptr));
    const auto inrelease = make_inrelease_text("x86_64", now, packages);
    const auto package_url = base13 + "/" + deb_name;
    const auto context = lite_context(driver, arch);

    const auto old_deb = make_deb_package(base / "r2-cache-old-deb", arch, old_driver,
                                          valid_deb_entries(arch, make_elf(old_driver)));
    auto install_old = [&](const std::filesystem::path& data) {
        auto request = deb_request_for(old_deb, data, old_driver, arch);
        const auto installed = install_verified_package(request);
        check(installed.ok, "r2 cache fixture old private installation");
    };
    auto make_options = [&](const std::filesystem::path& cache) {
        ResolverOptions options = repository_options(base, gpgv, gzip);
        options.cache_directory = cache;
        options.xz_executable = deb.xz_script.string();
        return options;
    };

    // Removal during active repository resolution leaves resolution and cache intact.
    {
        const auto data = base / "r2-remove-resolve-data";
        install_old(data);
        const auto cache = base / "r2-remove-resolve-cache";
        auto options = make_options(cache);
        FixtureFetch fixture;
        fixture.bodies[base13 + "/InRelease"] = inrelease;
        fixture.bodies[base13 + "/Packages.gz"] = packages;
        attach_fixture_fetch(options, fixture);
        auto original = options.fetch_override;
        bool removed = false;
        std::string remove_error;
        options.fetch_override = [&](const FetchRequest& request, FetchResponse& response,
                                     std::string& error) {
            if (request.url == base13 + "/InRelease" && !removed) {
                removed = remove_private_installation(data, remove_error);
            }
            return original(request, response, error);
        };
        const auto resolved = resolve_standalone_package(context, base / "r2-data", options, {});
        check(resolved.available && removed && remove_error.empty(),
              "removal during active repository resolution did not disrupt resolution");
        check(!std::filesystem::exists(install_root(data)),
              "removal during resolution removed private installation");
        const auto repo_dir = cache / "repos" / "debian13" / "x86_64";
        check(std::filesystem::is_regular_file(repo_dir / "InRelease") &&
              std::filesystem::is_regular_file(repo_dir / "Packages.gz") &&
              std::filesystem::is_regular_file(repo_dir / "Metadata-Date"),
              "removal during resolution preserved authenticated cache and rollback state");
        check(fixture.requests.size() == 2,
              "removal during resolution did not duplicate or suppress network requests");
    }

    // Removal while the signed InRelease cache lock is held cannot invalidate it.
    {
        const auto data = base / "r2-remove-inrelease-data";
        install_old(data);
        const auto cache = base / "r2-remove-inrelease-cache";
        auto options = make_options(cache);
        FixtureFetch fixture;
        fixture.bodies[base13 + "/InRelease"] = inrelease;
        fixture.bodies[base13 + "/Packages.gz"] = packages;
        attach_fixture_fetch(options, fixture);
        const auto repo_dir = cache / "repos" / "debian13" / "x86_64";
        const auto lock_path = repo_dir / ".lock";
        bool tested = false;
        options.test_cache_update_hook = [&](std::string_view stage) {
            if (stage != "inrelease" || tested) return;
            struct stat before {};
            check(::stat(lock_path.c_str(), &before) == 0,
                  "inrelease cache lock exists before removal");
            std::string remove_error;
            check(remove_private_installation(data, remove_error),
                  "remove during inrelease cache update");
            check(!std::filesystem::exists(install_root(data)),
                  "private root removed during inrelease cache update");
            struct stat after {};
            check(::stat(lock_path.c_str(), &after) == 0,
                  "inrelease cache lock path survives removal");
            check(after.st_dev == before.st_dev && after.st_ino == before.st_ino &&
                  cache_lock_held_and_same(lock_path, before),
                  "active inrelease cache lock inode remains locked after removal");
            tested = true;
        };
        const auto resolved = resolve_standalone_package(context, base / "r2-data", options, {});
        check(resolved.available && tested,
              "metadata cache update completed during concurrent removal");
        check(std::filesystem::is_regular_file(repo_dir / "InRelease") &&
              std::filesystem::is_regular_file(repo_dir / "Packages.gz") &&
              std::filesystem::is_regular_file(repo_dir / "Metadata-Date"),
              "inrelease removal did not erase cache or rollback state");
    }

    // Removal while the Packages.gz cache lock is held cannot invalidate it or
    // erase the already-written InRelease/Metadata-Date rollback baseline.
    {
        const auto data = base / "r2-remove-packages-data";
        install_old(data);
        const auto cache = base / "r2-remove-packages-cache";
        auto options = make_options(cache);
        FixtureFetch fixture;
        fixture.bodies[base13 + "/InRelease"] = inrelease;
        fixture.bodies[base13 + "/Packages.gz"] = packages;
        attach_fixture_fetch(options, fixture);
        const auto repo_dir = cache / "repos" / "debian13" / "x86_64";
        const auto lock_path = repo_dir / ".lock";
        bool tested = false;
        options.test_cache_update_hook = [&](std::string_view stage) {
            if (stage != "packages" || tested) return;
            struct stat before {};
            check(::stat(lock_path.c_str(), &before) == 0,
                  "packages cache lock exists before removal");
            check(std::filesystem::is_regular_file(repo_dir / "InRelease") &&
                  read_fixture_file(repo_dir / "Metadata-Date") ==
                      std::to_string(now) + "\n",
                  "signed metadata and rollback state present before packages update removal");
            std::string remove_error;
            check(remove_private_installation(data, remove_error),
                  "remove during packages cache update");
            check(!std::filesystem::exists(install_root(data)),
                  "private root removed during packages cache update");
            struct stat after {};
            check(::stat(lock_path.c_str(), &after) == 0 &&
                  after.st_dev == before.st_dev && after.st_ino == before.st_ino &&
                  cache_lock_held_and_same(lock_path, before),
                  "active packages cache lock remains held after removal");
            check(read_fixture_file(repo_dir / "InRelease") == inrelease &&
                  read_fixture_file(repo_dir / "Metadata-Date") ==
                      std::to_string(now) + "\n",
                  "removal during packages update preserved metadata and rollback state");
            tested = true;
        };
        const auto resolved = resolve_standalone_package(context, base / "r2-data", options, {});
        check(resolved.available && tested,
              "packages cache update completed during concurrent removal");
        check(std::filesystem::is_regular_file(repo_dir / "Packages.gz") &&
              read_fixture_file(repo_dir / "Metadata-Date") ==
                  std::to_string(now) + "\n",
              "packages update cache and rollback state preserved after removal");
    }

    // Removal during package cache write, then cached reinstallation and
    // tampered-cache rejection after ordinary removal.
    {
        const auto data = base / "r2-remove-package-data";
        install_old(data);
        const auto cache = base / "r2-remove-package-cache";
        auto options = make_options(cache);
        FixtureFetch fixture;
        fixture.bodies[base13 + "/InRelease"] = inrelease;
        fixture.bodies[base13 + "/Packages.gz"] = packages;
        fixture.bodies[package_url] = deb_bytes;
        attach_fixture_fetch(options, fixture);
        InstallOptions install_options;
        install_options.resolver = options;
        bool tested = false;
        install_options.test_after_package_cache_write = [&]() {
            if (tested) return;
            std::string remove_error;
            check(remove_private_installation(data, remove_error),
                  "remove during package cache update");
            check(!std::filesystem::exists(install_root(data)),
                  "old private root removed during package cache update");
            const auto cached_package = cache / "packages" / (deb_sha + ".deb");
            check(std::filesystem::is_regular_file(cached_package) &&
                  read_fixture_file(cached_package) == deb_bytes,
                  "package cache write preserved when removal runs during update");
            check(std::filesystem::is_regular_file(
                      cache / "repos" / "debian13" / "x86_64" / "Metadata-Date"),
                  "rollback state preserved during package cache update removal");
            tested = true;
        };
        const auto installed = install_online(context, data, {}, install_options);
        check(installed.ok && tested, "install completed after removal during package cache update");

        std::string remove_error;
        check(remove_private_installation(data, remove_error), "remove installed library preserving cache");
        check(remove_private_installation(data, remove_error), "idempotent removal preserving cache");
        const auto repo_dir = cache / "repos" / "debian13" / "x86_64";
        const auto cached_package = cache / "packages" / (deb_sha + ".deb");
        check(std::filesystem::is_regular_file(repo_dir / "InRelease") &&
              std::filesystem::is_regular_file(repo_dir / "Packages.gz") &&
              std::filesystem::is_regular_file(repo_dir / "Metadata-Date") &&
              std::filesystem::is_regular_file(cached_package),
              "ordinary removal preserves authenticated acquisition cache");

        fixture.requests.clear();
        auto cached = install_online(context, data, {}, install_options);
        check(cached.ok && fixture.requests.empty() &&
              cached.network.requests == 0 && cached.network.body_bytes == 0 &&
              cached.network.application_payload_bytes == 0 &&
              cached.cache_utilization == "metadata_cache_hit+package_cache_hit" &&
              cached.network.cache_read_bytes > 0 && cached.network.cache_write_bytes == 0,
              "reinstallation after removal reuses preserved authenticated cache");

        check(remove_private_installation(data, remove_error),
              "remove for tampered package cache test");
        write_file(cached_package, "tampered package cache", 0600);
        fixture.requests.clear();
        const auto package_retry = install_online(context, data, {}, install_options);
        check(package_retry.ok &&
              package_retry.cache_utilization.find("package_cache_rejected") != std::string::npos &&
              package_retry.network.package_body_bytes == deb_bytes.size() &&
              package_retry.total_network_bytes == deb_bytes.size() &&
              package_retry.application_payload_bytes == deb_bytes.size() &&
              fixture.requests.size() == 1 && fixture.requests[0] == package_url,
              "tampered package cache rejected after removal without touching metadata cache");

        check(remove_private_installation(data, remove_error),
              "remove for tampered metadata cache test");
        write_file(repo_dir / "Packages.gz", "tampered packages index", 0600);
        fixture.requests.clear();
        const auto metadata_retry = install_online(context, data, {}, install_options);
        check(metadata_retry.ok &&
              metadata_retry.cache_utilization.find("cache_rejected") != std::string::npos &&
              metadata_retry.network.metadata_body_bytes == packages.size() &&
              metadata_retry.total_network_bytes == packages.size() &&
              metadata_retry.application_payload_bytes == 0 &&
              fixture.requests.size() == 1 && fixture.requests[0] == base13 + "/Packages.gz",
              "tampered metadata cache rejected after removal without package download");
    }

    // Monotonic metadata rollback protection survives ordinary removal.
    {
        const auto data = base / "r2-rollback-data";
        const auto cache = base / "r2-rollback-cache";
        auto options = make_options(cache);
        FixtureFetch fixture;
        fixture.bodies[base13 + "/InRelease"] = inrelease;
        fixture.bodies[base13 + "/Packages.gz"] = packages;
        fixture.bodies[package_url] = deb_bytes;
        attach_fixture_fetch(options, fixture);
        InstallOptions install_options;
        install_options.resolver = options;
        const auto installed = install_online(context, data, {}, install_options);
        check(installed.ok, "rollback fixture lightweight installation");
        std::string remove_error;
        check(remove_private_installation(data, remove_error),
              "remove installation before rollback state check");
        const auto repo_dir = cache / "repos" / "debian13" / "x86_64";
        const auto state_path = repo_dir / "Metadata-Date";
        check(read_fixture_file(state_path) == std::to_string(now) + "\n",
              "ordinary removal preserves monotonic Metadata-Date state");
        write_file(repo_dir / "InRelease", "tampered cached inrelease", 0600);
        const auto older_inrelease = make_inrelease_text("x86_64", now - 3600, packages);
        FixtureFetch older_fixture;
        older_fixture.bodies[base13 + "/InRelease"] = older_inrelease;
        older_fixture.bodies[base13 + "/Packages.gz"] = packages;
        auto older_options = make_options(cache);
        attach_fixture_fetch(older_options, older_fixture);
        const auto replay = resolve_standalone_package(context, data, older_options, {});
        check(!replay.available && replay.reason == "repository_metadata_rollback",
              "older signed metadata rejected via preserved rollback state after removal");
        check(read_fixture_file(state_path) == std::to_string(now) + "\n",
              "rollback state unchanged after rejected replay");
    }

    // Concurrent installation and removal retain lock ordering with a barrier
    // instead of timing sleeps.
    {
        const auto data = base / "r2-concurrent-data";
        InstallRequest request = deb_request_for(deb, data, driver, arch);
        std::mutex mutex;
        std::condition_variable cv;
        bool extracting = false;
        bool remove_ready = false;
        bool lock_observed_held = false;
        std::atomic<bool> remove_ok{false};
        std::string remove_error;
        std::thread remover([&]() {
            {
                std::unique_lock<std::mutex> lock(mutex);
                cv.wait(lock, [&]() { return extracting; });
            }
            const auto lock_path = install_root(data).parent_path() / ".lock";
            const int fd = ::open(lock_path.c_str(), O_RDWR | O_CLOEXEC | O_NOFOLLOW);
            bool held = false;
            if (fd >= 0) {
                held = ::flock(fd, LOCK_EX | LOCK_NB) != 0 &&
                    (errno == EWOULDBLOCK || errno == EAGAIN);
                ::close(fd);
            }
            {
                std::lock_guard<std::mutex> lock(mutex);
                lock_observed_held = held;
                remove_ready = true;
            }
            cv.notify_all();
            remove_ok.store(remove_private_installation(data, remove_error));
        });
        request.progress = [&](std::string_view step) {
            if (step == "Extracting NVAPI") {
                std::unique_lock<std::mutex> lock(mutex);
                extracting = true;
                cv.notify_all();
                cv.wait(lock, [&]() { return remove_ready; });
            }
        };
        const auto installed = install_verified_package(request);
        remover.join();
        check(installed.ok && remove_ok.load() && remove_error.empty() &&
              lock_observed_held,
              "concurrent removal observed installer lock and completed after install");
        check(!std::filesystem::exists(install_root(data)),
              "concurrent install/remove left no private root after lock ordering");
    }
}

void r2_wizard_accounting_tests(const std::filesystem::path& base,
                                const std::string& fake_nvapi_path) {
    const auto arch = host_architecture();
    const std::string driver = "595.99.02";
    const auto scripts = base / "r2-wizard-scripts";
    const auto gpgv = make_fake_gpgv(scripts, "gpgv", valid_fake_status(), 0);
    const auto gzip = make_fake_gzip(scripts);
    const std::string base13 = "https://developer.download.nvidia.com/compute/cuda/repos/debian13/x86_64";
    const std::string base12 = "https://developer.download.nvidia.com/compute/cuda/repos/debian12/x86_64";
    std::string library_bytes;
    if (!fake_nvapi_path.empty()) {
        std::ifstream file(fake_nvapi_path, std::ios::binary);
        check(bool(file), "fake nvapi readable for r2 wizard tests");
        library_bytes.assign(std::istreambuf_iterator<char>(file), {});
    } else {
        library_bytes = make_elf(driver);
    }
    const auto deb = make_deb_package(base / "r2-wizard-deb", arch, driver,
                                      valid_deb_entries(arch, library_bytes));
    const std::string deb_name = deb.package.filename().string();
    const std::string deb_bytes = read_fixture_file(deb.package);
    const std::string deb_sha = sha256_text(deb_bytes);
    const std::string package_arch = arch == "x86_64" ? "amd64" : "arm64";
    const std::string packages = packages_stanza(driver + "-1", package_arch,
        deb_name, deb_bytes.size(), deb_sha, "libc6 (>= 2.34)");
    const auto now = static_cast<std::int64_t>(std::time(nullptr));
    const auto inrelease = make_inrelease_text("x86_64", now, packages);
    const auto package_url = base13 + "/" + deb_name;
    const std::string state_text = std::to_string(now) + "\n";
    const auto context = lite_context(driver, arch);
    auto make_options = [&](const std::filesystem::path& cache) {
        ResolverOptions options = repository_options(base, gpgv, gzip);
        options.cache_directory = cache;
        options.xz_executable = deb.xz_script.string();
        return options;
    };
    auto manifest_has = [](const std::string& manifest, const char* field,
                           std::uint64_t value) {
        return manifest.find(std::string("\"") + field + "\": " +
                             std::to_string(value)) != std::string::npos;
    };

    NetworkAccounting prior;
    prior.requests = 2;
    prior.body_bytes = 500;
    prior.header_bytes = 32;
    prior.failed_attempt_bytes = 66;
    prior.metadata_body_bytes = 500;
    prior.cache_read_bytes = 22;
    prior.cache_write_bytes = 33;
    prior.complete = true;

    // Lightweight installation succeeds: prior availability checks plus this
    // installation are counted exactly once each.
    {
        const auto data = base / "r2-wizard-light-data";
        const auto cache = base / "r2-wizard-light-cache";
        auto options = make_options(cache);
        FixtureFetch fixture;
        fixture.bodies[base13 + "/InRelease"] = inrelease;
        fixture.bodies[base13 + "/Packages.gz"] = packages;
        fixture.bodies[package_url] = deb_bytes;
        attach_fixture_fetch(options, fixture);
        InstallOptions io;
        io.resolver = options;
        io.prior_network = prior;
        const auto installed = install_online(context, data, {}, io);
        const std::uint64_t expected_requests = prior.requests + 3;
        const std::uint64_t expected_body = prior.body_bytes + inrelease.size() +
            packages.size() + deb_bytes.size();
        const std::uint64_t expected_header = prior.header_bytes;
        const std::uint64_t expected_metadata = prior.metadata_body_bytes +
            inrelease.size() + packages.size();
        const std::uint64_t expected_package = prior.package_body_bytes + deb_bytes.size();
        const std::uint64_t expected_app = prior.application_payload_bytes + deb_bytes.size();
        const std::uint64_t expected_cache_read = prior.cache_read_bytes + state_text.size();
        const std::uint64_t expected_cache_write = prior.cache_write_bytes +
            inrelease.size() + state_text.size() + packages.size() + deb_bytes.size();
        const std::uint64_t expected_transport = expected_body + expected_header;
        check(installed.ok && installed.acquisition_method == "official_nvidia_standalone_deb",
              "wizard lightweight success transaction installed");
        check(installed.network.requests == expected_requests &&
              installed.network.body_bytes == expected_body &&
              installed.network.header_bytes == expected_header &&
              installed.network.transport_bytes() == expected_transport &&
              installed.network.metadata_body_bytes == expected_metadata &&
              installed.network.package_body_bytes == expected_package &&
              installed.network.checksum_probe_body_bytes == prior.checksum_probe_body_bytes &&
              installed.network.application_payload_bytes == expected_app &&
              installed.network.overhead_bytes() == expected_transport - expected_app &&
              installed.network.failed_attempt_bytes == prior.failed_attempt_bytes &&
              installed.network.cache_read_bytes == expected_cache_read &&
              installed.network.cache_write_bytes == expected_cache_write &&
              installed.network.complete && installed.network_accounting_complete &&
              installed.network_accounting_present,
              "wizard lightweight cumulative accounting exact without double-counting");
        check(fixture.requests.size() == 3 &&
              std::count(fixture.requests.begin(), fixture.requests.end(), package_url) == 1,
              "wizard lightweight transaction fetched package exactly once");
        const auto manifest = read_fixture_file(install_root(data) / "manifest.json");
        check(manifest_has(manifest, "total_network_bytes", expected_body) &&
              manifest_has(manifest, "metadata_network_bytes", expected_metadata) &&
              manifest_has(manifest, "application_payload_bytes", expected_app) &&
              manifest_has(manifest, "network_header_bytes", expected_header) &&
              manifest_has(manifest, "network_transport_bytes", expected_transport) &&
              manifest_has(manifest, "transport_overhead_bytes", expected_transport - expected_app) &&
              manifest_has(manifest, "cache_read_bytes", expected_cache_read) &&
              manifest_has(manifest, "cache_write_bytes", expected_cache_write) &&
              manifest.find("\"network_accounting_complete\": true") != std::string::npos,
              "wizard lightweight manifest records complete cumulative provenance");
    }

    // Incomplete flag propagates from prior stages and from an incomplete
    // package observation into result and manifest.
    {
        const auto data = base / "r2-wizard-incomplete-prior-data";
        auto options = make_options(base / "r2-wizard-incomplete-prior-cache");
        FixtureFetch fixture;
        fixture.bodies[base13 + "/InRelease"] = inrelease;
        fixture.bodies[base13 + "/Packages.gz"] = packages;
        fixture.bodies[package_url] = deb_bytes;
        attach_fixture_fetch(options, fixture);
        InstallOptions io;
        io.resolver = options;
        io.prior_network = prior;
        io.prior_network.complete = false;
        const auto installed = install_online(context, data, {}, io);
        const auto manifest = read_fixture_file(install_root(data) / "manifest.json");
        check(installed.ok && !installed.network.complete &&
              !installed.network_accounting_complete && installed.network_accounting_present &&
              manifest.find("\"network_accounting_complete\": false") != std::string::npos,
              "prior incomplete accounting propagates to success result and manifest");
    }
    {
        const auto data = base / "r2-wizard-incomplete-package-data";
        auto options = make_options(base / "r2-wizard-incomplete-package-cache");
        FixtureFetch fixture;
        fixture.bodies[base13 + "/InRelease"] = inrelease;
        fixture.bodies[base13 + "/Packages.gz"] = packages;
        fixture.bodies[package_url] = deb_bytes;
        fixture.incomplete_accounting[package_url] = true;
        attach_fixture_fetch(options, fixture);
        InstallOptions io;
        io.resolver = options;
        io.prior_network = prior;
        const auto installed = install_online(context, data, {}, io);
        const auto manifest = read_fixture_file(install_root(data) / "manifest.json");
        check(installed.ok && !installed.network.complete &&
              !installed.network_accounting_complete &&
              manifest.find("\"network_accounting_complete\": false") != std::string::npos,
              "incomplete package observation propagates to result and manifest");
    }

    const std::string no_package =
        "Package: unrelated\nVersion: 1.0\nArchitecture: amd64\nDescription: fixture\n";
    const auto unavailable_inrelease = make_inrelease_text("x86_64", now, no_package);
    const auto run_fixture = make_package(base / "r2-wizard-run", driver, arch,
                                          valid_entries(library_bytes));
    const std::string run_name = run_fixture.path.filename().string();
    const std::string run_bytes_text = read_fixture_file(run_fixture.path);
    const std::string run_url = official_package_url(driver, arch);
    const std::string checksum_url = official_checksum_url(driver, arch);
    const std::string checksum_text = run_fixture.sha256 + "  " + run_name + "\n";
    const std::string head_headers = "Content-Length: " +
        std::to_string(run_bytes_text.size()) + "\r\n\r\n";
    const std::uint64_t metadata_total =
        2 * static_cast<std::uint64_t>(unavailable_inrelease.size() + no_package.size());
    const std::uint64_t metadata_cache_write =
        2 * static_cast<std::uint64_t>(unavailable_inrelease.size() + state_text.size() +
                                       no_package.size());

    // Lightweight resolution fails and the separate .run fallback is declined.
    {
        const auto data = base / "r2-wizard-decline-data";
        auto options = make_options(base / "r2-wizard-decline-cache");
        FixtureFetch fixture;
        fixture.bodies[base13 + "/InRelease"] = unavailable_inrelease;
        fixture.bodies[base13 + "/Packages.gz"] = no_package;
        fixture.bodies[base12 + "/InRelease"] = unavailable_inrelease;
        fixture.bodies[base12 + "/Packages.gz"] = no_package;
        fixture.head_lengths[run_url] = run_bytes_text.size();
        attach_fixture_fetch(options, fixture);
        InstallOptions io;
        io.resolver = options;
        io.prior_network = prior;
        int consent_calls = 0;
        std::uint64_t observed_size = 0;
        std::string observed_probe_error;
        std::string observed_reason;
        io.fallback_consent = [&](std::uint64_t expected_size, std::string_view probe_error,
                                  std::string_view reason) {
            ++consent_calls;
            observed_size = expected_size;
            observed_probe_error.assign(probe_error);
            observed_reason.assign(reason);
            return false;
        };
        const auto result = install_online(context, data, {}, io);
        const std::uint64_t expected_requests = prior.requests + 5;
        const std::uint64_t expected_body = prior.body_bytes + metadata_total;
        const std::uint64_t expected_header = prior.header_bytes + head_headers.size();
        const std::uint64_t expected_transport = expected_body + expected_header;
        const std::uint64_t expected_cache_read = prior.cache_read_bytes + 2 * state_text.size();
        check(!result.ok && result.state == "unavailable" &&
              result.reason == "large_run_fallback_declined" &&
              result.network_accounting_present && result.network.complete,
              "wizard declined fallback returns explicit unavailable result");
        check(consent_calls == 1 && observed_size == run_bytes_text.size() &&
              observed_probe_error.empty() &&
              observed_reason.find("package_version_unavailable") != std::string::npos,
              "wizard fallback consent receives bounded HEAD size and reason");
        check(fixture.requests.size() == 5 &&
              std::count(fixture.requests.begin(), fixture.requests.end(), run_url) == 1 &&
              std::find(fixture.requests.begin(), fixture.requests.end(), checksum_url) ==
                  fixture.requests.end(),
              "declined fallback made only one HEAD probe and downloaded no archive or checksum");
        check(result.network.requests == expected_requests &&
              result.network.body_bytes == expected_body &&
              result.network.header_bytes == expected_header &&
              result.network.transport_bytes() == expected_transport &&
              result.network.metadata_body_bytes == prior.metadata_body_bytes + metadata_total &&
              result.network.package_body_bytes == prior.package_body_bytes &&
              result.network.application_payload_bytes == prior.application_payload_bytes &&
              result.network.failed_attempt_bytes == prior.failed_attempt_bytes &&
              result.network.cache_read_bytes == expected_cache_read &&
              result.network.cache_write_bytes == prior.cache_write_bytes + metadata_cache_write,
              "declined fallback preserves cumulative accounting including probe and cache I/O");
        check(!std::filesystem::exists(install_root(data) / "manifest.json"),
              "declined fallback published no installation manifest");
    }

    // Lightweight resolution fails, explicit fallback succeeds.
    {
        const auto data = base / "r2-wizard-fallback-data";
        auto options = make_options(base / "r2-wizard-fallback-cache");
        options.zstd_executable = (run_fixture.path.parent_path() / "fake-zstd.sh").string();
        FixtureFetch fixture;
        fixture.bodies[base13 + "/InRelease"] = unavailable_inrelease;
        fixture.bodies[base13 + "/Packages.gz"] = no_package;
        fixture.bodies[base12 + "/InRelease"] = unavailable_inrelease;
        fixture.bodies[base12 + "/Packages.gz"] = no_package;
        fixture.bodies[checksum_url] = checksum_text;
        fixture.bodies[run_url] = run_bytes_text;
        fixture.head_lengths[run_url] = run_bytes_text.size();
        attach_fixture_fetch(options, fixture);
        InstallOptions io;
        io.resolver = options;
        io.prior_network = prior;
        int consent_calls = 0;
        std::uint64_t observed_size = 0;
        io.fallback_consent = [&](std::uint64_t expected_size, std::string_view,
                                  std::string_view) {
            ++consent_calls;
            observed_size = expected_size;
            return true;
        };
        std::vector<std::string> progress;
        const auto result = install_online(context, data,
            [&](std::string_view step) { progress.push_back(std::string(step)); }, io);
        const std::uint64_t expected_requests = prior.requests + 7;
        const std::uint64_t expected_body = prior.body_bytes + metadata_total +
            checksum_text.size() + run_bytes_text.size();
        const std::uint64_t expected_header = prior.header_bytes + head_headers.size();
        const std::uint64_t expected_transport = expected_body + expected_header;
        const std::uint64_t expected_cache_read = prior.cache_read_bytes + 2 * state_text.size();
        const std::uint64_t expected_metadata = prior.metadata_body_bytes + metadata_total;
        const std::uint64_t expected_package = prior.package_body_bytes + run_bytes_text.size();
        const std::uint64_t expected_checksum = prior.checksum_probe_body_bytes + checksum_text.size();
        const std::uint64_t expected_app = prior.application_payload_bytes + run_bytes_text.size();
        const std::uint64_t expected_cache_write = prior.cache_write_bytes + metadata_cache_write;
        check(result.ok && result.acquisition_method == "official_nvidia_run_fallback" &&
              result.package_format == "run" && consent_calls == 1 &&
              observed_size == run_bytes_text.size(),
              "wizard authorized fallback installed with one consent and bounded size");
        check(fixture.requests.size() == 7 &&
              std::count(fixture.requests.begin(), fixture.requests.end(), run_url) == 2 &&
              std::count(fixture.requests.begin(), fixture.requests.end(), checksum_url) == 1,
              "wizard fallback fetched metadata, HEAD, checksum and archive exactly once each");
        check(result.network.requests == expected_requests &&
              result.network.body_bytes == expected_body &&
              result.network.header_bytes == expected_header &&
              result.network.transport_bytes() == expected_transport &&
              result.network.metadata_body_bytes == expected_metadata &&
              result.network.package_body_bytes == expected_package &&
              result.network.checksum_probe_body_bytes == expected_checksum &&
              result.network.application_payload_bytes == expected_app &&
              result.network.overhead_bytes() == expected_transport - expected_app &&
              result.network.failed_attempt_bytes == prior.failed_attempt_bytes &&
              result.network.cache_read_bytes == expected_cache_read &&
              result.network.cache_write_bytes == expected_cache_write &&
              result.network.complete && result.network_accounting_complete,
              "wizard fallback cumulative accounting exact without double-counting");
        check(std::any_of(progress.begin(), progress.end(), [](const std::string& step) {
                  return step.find("Large .run fallback explicitly authorized") != std::string::npos;
              }),
              "wizard fallback progress reports explicit authorization and expected size");
        const auto manifest = read_fixture_file(install_root(data) / "manifest.json");
        check(manifest_has(manifest, "total_network_bytes", expected_body) &&
              manifest_has(manifest, "metadata_network_bytes", expected_metadata) &&
              manifest_has(manifest, "application_payload_bytes", expected_app) &&
              manifest_has(manifest, "network_header_bytes", expected_header) &&
              manifest_has(manifest, "network_transport_bytes", expected_transport) &&
              manifest_has(manifest, "transport_overhead_bytes", expected_transport - expected_app) &&
              manifest_has(manifest, "cache_read_bytes", expected_cache_read) &&
              manifest_has(manifest, "cache_write_bytes", expected_cache_write) &&
              manifest.find("\"network_accounting_complete\": true") != std::string::npos,
              "wizard fallback manifest records complete cumulative provenance");
    }

    // HEAD size probe failure still yields explicit consent with unknown size
    // and bounded cumulative accounting for a declined fallback.
    {
        const auto data = base / "r2-wizard-headfail-data";
        auto options = make_options(base / "r2-wizard-headfail-cache");
        FixtureFetch fixture;
        fixture.bodies[base13 + "/InRelease"] = unavailable_inrelease;
        fixture.bodies[base13 + "/Packages.gz"] = no_package;
        fixture.bodies[base12 + "/InRelease"] = unavailable_inrelease;
        fixture.bodies[base12 + "/Packages.gz"] = no_package;
        attach_fixture_fetch(options, fixture);
        InstallOptions io;
        io.resolver = options;
        io.prior_network = prior;
        int consent_calls = 0;
        std::uint64_t observed_size = 123;
        std::string observed_probe_error;
        io.fallback_consent = [&](std::uint64_t expected_size, std::string_view probe_error,
                                  std::string_view) {
            ++consent_calls;
            observed_size = expected_size;
            observed_probe_error.assign(probe_error);
            return false;
        };
        const auto result = install_online(context, data, {}, io);
        const std::uint64_t expected_requests = prior.requests + 5;
        const std::uint64_t expected_body = prior.body_bytes + metadata_total;
        check(!result.ok && result.reason == "large_run_fallback_declined" &&
              consent_calls == 1 && observed_size == 0 &&
              !observed_probe_error.empty(),
              "HEAD probe failure reported as unknown size and declined cleanly");
        check(fixture.requests.size() == 5 &&
              std::count(fixture.requests.begin(), fixture.requests.end(), run_url) == 1 &&
              result.network.requests == expected_requests &&
              result.network.body_bytes == expected_body &&
              result.network.header_bytes == prior.header_bytes &&
              result.network.failed_attempt_bytes == prior.failed_attempt_bytes &&
              result.network.cache_write_bytes == prior.cache_write_bytes + metadata_cache_write,
              "HEAD failure transaction accounting includes failed probe request once");
    }

    // Fallback fails after a measurable partial archive transfer.
    {
        const auto data = base / "r2-wizard-partial-data";
        auto options = make_options(base / "r2-wizard-partial-cache");
        FixtureFetch fixture;
        fixture.bodies[base13 + "/InRelease"] = unavailable_inrelease;
        fixture.bodies[base13 + "/Packages.gz"] = no_package;
        fixture.bodies[base12 + "/InRelease"] = unavailable_inrelease;
        fixture.bodies[base12 + "/Packages.gz"] = no_package;
        fixture.bodies[checksum_url] = checksum_text;
        fixture.failed_partial_bodies[run_url] = 555;
        fixture.failed_partial_headers[run_url] = 44;
        attach_fixture_fetch(options, fixture);
        auto original = options.fetch_override;
        options.fetch_override = [&](const FetchRequest& request, FetchResponse& response,
                                     std::string& error) {
            if (request.head && request.url == run_url) {
                fixture.requests.push_back(request.url);
                write_file(request.output, head_headers, 0600);
                response.request_attempted = true;
                response.accounting_complete = true;
                response.effective_url = request.url;
                response.content_length = run_bytes_text.size();
                response.body_bytes_received = 0;
                response.header_bytes_received = head_headers.size();
                return true;
            }
            return original(request, response, error);
        };
        InstallOptions io;
        io.resolver = options;
        io.prior_network = prior;
        io.fallback_consent = [&](std::uint64_t, std::string_view, std::string_view) {
            return true;
        };
        const auto result = install_online(context, data, {}, io);
        const std::uint64_t expected_requests = prior.requests + 7;
        const std::uint64_t expected_body = prior.body_bytes + metadata_total +
            checksum_text.size() + 555;
        const std::uint64_t expected_header = prior.header_bytes + head_headers.size() + 44;
        const std::uint64_t expected_transport = expected_body + expected_header;
        const std::uint64_t expected_cache_read = prior.cache_read_bytes + 2 * state_text.size();
        check(!result.ok && result.reason == "package_download_failed" &&
              !std::filesystem::exists(install_root(data) / "manifest.json"),
              "wizard fallback partial download failed cleanly without manifest");
        check(result.network.requests == expected_requests &&
              result.network.body_bytes == expected_body &&
              result.network.header_bytes == expected_header &&
              result.network.transport_bytes() == expected_transport &&
              result.network.metadata_body_bytes == prior.metadata_body_bytes + metadata_total &&
              result.network.package_body_bytes == prior.package_body_bytes + 555 &&
              result.network.checksum_probe_body_bytes ==
                  prior.checksum_probe_body_bytes + checksum_text.size() &&
              result.network.application_payload_bytes == prior.application_payload_bytes &&
              result.network.failed_attempt_bytes == prior.failed_attempt_bytes + 555 + 44 &&
              result.network.cache_read_bytes == expected_cache_read &&
              result.network.cache_write_bytes == prior.cache_write_bytes + metadata_cache_write &&
              result.network.complete && result.network_accounting_complete,
              "wizard partial fallback failure accounts partial bytes without payload claim");
    }

    // Cached fallback resolution: status availability check hits cache, then
    // installation reuses metadata cache and fetches only HEAD/checksum/run.
    {
        const auto data = base / "r2-wizard-cached-data";
        const auto cache = base / "r2-wizard-cached-cache";
        auto options = make_options(cache);
        options.zstd_executable = (run_fixture.path.parent_path() / "fake-zstd.sh").string();
        FixtureFetch fixture;
        fixture.bodies[base13 + "/InRelease"] = unavailable_inrelease;
        fixture.bodies[base13 + "/Packages.gz"] = no_package;
        fixture.bodies[base12 + "/InRelease"] = unavailable_inrelease;
        fixture.bodies[base12 + "/Packages.gz"] = no_package;
        fixture.bodies[checksum_url] = checksum_text;
        fixture.bodies[run_url] = run_bytes_text;
        fixture.head_lengths[run_url] = run_bytes_text.size();
        attach_fixture_fetch(options, fixture);
        InstallOptions first_options;
        first_options.resolver = options;
        first_options.fallback_consent = [&](std::uint64_t, std::string_view, std::string_view) {
            return true;
        };
        const auto first = install_online(context, data, {}, first_options);
        check(first.ok, "cached fallback fixture first installation");
        std::string remove_error;
        check(remove_private_installation(data, remove_error),
              "remove fallback install preserving metadata cache");
        const auto checked_status = check_status(context, data, true, true, options);
        check(checked_status.package_status == "unavailable" &&
              checked_status.network_accounting_present &&
              checked_status.network.requests == 0 &&
              checked_status.network.cache_read_bytes > 0 &&
              checked_status.network.complete,
              "wizard availability check uses authenticated cache without network");
        fixture.requests.clear();
        InstallOptions cached_options;
        cached_options.resolver = options;
        cached_options.prior_network = checked_status.network;
        cached_options.fallback_consent = [&](std::uint64_t, std::string_view, std::string_view) {
            return true;
        };
        const auto cached = install_online(context, data, {}, cached_options);
        const std::uint64_t one_resolution_cache_read =
            2 * static_cast<std::uint64_t>(state_text.size() + unavailable_inrelease.size() +
                                           no_package.size());
        const std::uint64_t expected_cache_read = 2 * one_resolution_cache_read;
        const std::uint64_t expected_body = static_cast<std::uint64_t>(
            checksum_text.size() + run_bytes_text.size());
        const std::uint64_t expected_transport = expected_body + head_headers.size();
        const std::uint64_t expected_app = run_bytes_text.size();
        check(cached.ok && cached.acquisition_method == "official_nvidia_run_fallback",
              "cached fallback transaction installed from preserved metadata cache");
        check(fixture.requests.size() == 3 &&
              std::count(fixture.requests.begin(), fixture.requests.end(), run_url) == 2 &&
              std::count(fixture.requests.begin(), fixture.requests.end(), checksum_url) == 1 &&
              std::find_if(fixture.requests.begin(), fixture.requests.end(),
                  [&](const std::string& url) {
                      return url.rfind("https://developer.download.nvidia.com/", 0) == 0;
                  }) == fixture.requests.end(),
              "cached fallback resolution performed no repository metadata network request");
        check(cached.network.requests == 3 &&
              cached.network.body_bytes == expected_body &&
              cached.network.header_bytes == head_headers.size() &&
              cached.network.transport_bytes() == expected_transport &&
              cached.network.metadata_body_bytes == 0 &&
              cached.network.application_payload_bytes == expected_app &&
              cached.network.overhead_bytes() == expected_transport - expected_app &&
              cached.network.cache_read_bytes == expected_cache_read &&
              cached.network.cache_write_bytes == 0 &&
              cached.network.complete && cached.network_accounting_complete,
              "cached wizard fallback accounting distinguishes cache reads from network payload");
        const auto manifest = read_fixture_file(install_root(data) / "manifest.json");
        check(manifest_has(manifest, "total_network_bytes", expected_body) &&
              manifest_has(manifest, "application_payload_bytes", expected_app) &&
              manifest_has(manifest, "network_transport_bytes", expected_transport) &&
              manifest_has(manifest, "transport_overhead_bytes", expected_transport - expected_app) &&
              manifest_has(manifest, "cache_read_bytes", expected_cache_read) &&
              manifest_has(manifest, "cache_write_bytes", 0) &&
              manifest.find("\"network_accounting_complete\": true") != std::string::npos,
              "cached wizard fallback manifest records cumulative cache/network provenance");
    }
}
#endif

int main(int argc, char** argv) {
    try {
        const std::string fake_nvapi = argc >= 2 ? argv[1] : std::string{};
#ifndef _WIN32
        ::unsetenv("TST_NVAPI_LIBRARY");
#endif
        const auto base = scratch();
        std::filesystem::create_directories(base);
#ifndef _WIN32
        ::chmod(base.c_str(), 0700);
#endif
        struct Cleanup {
            std::filesystem::path path;
            ~Cleanup() { std::error_code ec; std::filesystem::remove_all(path, ec); }
        } cleanup{base};
        pure_contract_tests(base);
        install_verify_remove_and_tamper(base, fake_nvapi);
        malicious_archive_tests(base);
#ifndef _WIN32
        deb_install_and_malicious_tests(base, fake_nvapi);
        repository_parsing_and_signature_tests(base);
        resolver_tests(base);
        online_install_and_fallback_tests(base, fake_nvapi);
        mocha005_network_failure_tests(base);
        r1_offline_staging_tests(base, fake_nvapi);
        r1_repository_binding_and_expiry_tests(base);
        r1_accounting_tests(base, fake_nvapi);
        r2_offline_special_file_tests(base, fake_nvapi);
        r2_cache_removal_tests(base, fake_nvapi);
        r2_wizard_accounting_tests(base, fake_nvapi);
#endif
        std::cout << "PASS: " << checks << " Aurel installer integrity, loading and removal assertions\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << "\n";
        return 1;
    }
}
