// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
#pragma once
// Product naming transition: tst-miner -> tst-swap-miner (BRAND-001).
//
// Public name:   TST Swap Miner.
// Legacy names:  executable "tst-miner", per-user directory "tst-miner".
// Policy:        canonical per-user directories are always tst-swap-miner.
//   * If the canonical directory exists it wins; the legacy directory is left
//     untouched and never overwritten.
//   * If only a legacy directory exists it is copied once to the canonical
//     directory (regular files and directories only, permissions preserved,
//     no symlinks followed, no overwrites). The legacy directory is kept.
//   * If copying fails, the legacy directory remains in use for compatibility.
//   * A fresh installation creates the canonical directory.
// The legacy tree is never modified or deleted.
#include <filesystem>
#include <chrono>
#include <atomic>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <linux/fs.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace tst::naming {
inline constexpr std::string_view legacy_name = "tst-miner";
inline constexpr std::string_view new_name = "tst-swap-miner";
inline constexpr bool fresh_installs_use_new_name = true;

namespace detail {
// A staging directory is never an authoritative configuration path. A
// process interrupted before publication can leave a private staging copy,
// but subsequent lookups still see the complete legacy directory.
struct MigrationStage {
    std::filesystem::path path;
    ~MigrationStage() {
        if (path.empty()) return;
        std::error_code ignored;
        std::filesystem::remove_all(path, ignored);
    }
};

inline bool create_private_directory(const std::filesystem::path& path) {
#ifdef _WIN32
    // The per-user application parent supplies the inherited Windows ACL.
    return CreateDirectoryW(path.c_str(), nullptr) != 0;
#else
    return ::mkdir(path.c_str(), 0700) == 0;
#endif
}

inline bool publish_directory(const std::filesystem::path& stage,
                              const std::filesystem::path& canonical) {
#ifdef _WIN32
    return MoveFileW(stage.c_str(), canonical.c_str()) != 0;
#else
    // POSIX rename can replace an existing empty directory. Require the
    // kernel's atomic no-replace operation so even a concurrent fresh writer
    // or an empty canonical directory retains priority.
    return ::syscall(SYS_renameat2, AT_FDCWD, stage.c_str(), AT_FDCWD,
                     canonical.c_str(), RENAME_NOREPLACE) == 0;
#endif
}

inline bool copy_legacy_tree(const std::filesystem::path& legacy,
                             const std::filesystem::path& canonical) {
    std::error_code ec;
    static std::atomic<unsigned long long> sequence{0};
    const auto timestamp = std::chrono::steady_clock::now().time_since_epoch().count();
    MigrationStage stage;
    const auto staging = canonical.parent_path() / (".tst-swap-miner-migration-" +
        std::to_string(timestamp) + "-" + std::to_string(sequence.fetch_add(1)));
    if (!create_private_directory(staging)) return false;
    stage.path = staging;
    struct DirectoryPermission {
        std::filesystem::path path;
        std::filesystem::perms permissions;
    };
    std::vector<DirectoryPermission> directories;
#ifndef _WIN32
    const auto legacy_status = std::filesystem::status(legacy, ec);
    if (ec) return false;
    directories.push_back({staging, legacy_status.permissions()});
#endif
    auto it = std::filesystem::recursive_directory_iterator(legacy, ec);
    const std::filesystem::recursive_directory_iterator end;
    for (; !ec && it != end; it.increment(ec)) {
        const auto source = it->path();
        const auto relative = source.lexically_relative(legacy);
        if (relative.empty() || *relative.begin() == "..") return false;
        const auto target = staging / relative;
        const auto status = it->symlink_status(ec);
        if (ec || std::filesystem::is_symlink(status)) return false;
#ifdef _WIN32
        // Junctions and other reparse points can appear as directories even
        // when symlink_status does not classify them as symbolic links.
        const auto attrs = GetFileAttributesW(source.c_str());
        if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_REPARSE_POINT)) return false;
#endif
        if (std::filesystem::is_directory(status)) {
            if (!create_private_directory(target)) return false;
#ifndef _WIN32
            directories.push_back({target, status.permissions()});
#endif
        } else if (std::filesystem::is_regular_file(status)) {
            if (!std::filesystem::copy_file(source, target, std::filesystem::copy_options::none, ec) || ec)
                return false;
#ifndef _WIN32
            std::filesystem::permissions(target, status.permissions(), std::filesystem::perm_options::replace, ec);
            if (ec) return false;
#endif
        } else {
            return false;
        }
    }
    if (ec) return false;
#ifndef _WIN32
    // Keep the staging root private until all descendants are complete. The
    // exact original permissions become visible only with the completed tree.
    for (auto dir = directories.rbegin(); dir != directories.rend(); ++dir) {
        std::filesystem::permissions(dir->path, dir->permissions, std::filesystem::perm_options::replace, ec);
        if (ec) return false;
    }
#endif
    if (!publish_directory(staging, canonical)) return false;
    stage.path.clear();
    return true;
}
} // namespace detail

// Resolve a per-user application directory beneath `base`.
inline std::filesystem::path application_directory(const std::filesystem::path& base,
                                                   bool migrate_legacy) {
    if (base.empty()) return {};
    const auto preferred = base / std::string(new_name);
    const auto legacy = base / std::string(legacy_name);
    std::error_code ec;
    if (std::filesystem::exists(preferred, ec)) {
        // Never overwrite or replace an existing canonical directory or file.
        // If the canonical path is not a directory, keep using a usable legacy
        // directory rather than making existing settings unreachable.
        if (std::filesystem::is_directory(preferred, ec)) return preferred;
        if (std::filesystem::is_directory(legacy, ec)) return legacy;
        return preferred;
    }
    if (!migrate_legacy) {
        if (std::filesystem::is_directory(legacy, ec)) return legacy;
        return preferred;
    }
    const auto legacy_status = std::filesystem::symlink_status(legacy, ec);
    if (ec || !std::filesystem::exists(legacy_status)) return preferred;
    if (std::filesystem::is_symlink(legacy_status)) {
        if (std::filesystem::is_directory(legacy, ec)) return legacy;
        return preferred;
    }
    if (!std::filesystem::is_directory(legacy_status)) return preferred;
#ifdef _WIN32
    const auto attrs = GetFileAttributesW(legacy.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_REPARSE_POINT)) return legacy;
#endif
    if (detail::copy_legacy_tree(legacy, preferred)) return preferred;
    // A concurrent process may have created the canonical directory; prefer it.
    std::error_code canonical_ec;
    if (std::filesystem::is_directory(preferred, canonical_ec)) return preferred;
    // Copy failed safely: keep using the established legacy directory.
    return legacy;
}

inline std::filesystem::path application_directory(const std::filesystem::path& base) {
    return application_directory(base, true);
}

// True for either launcher file name, with or without the Windows suffix.
inline bool is_launcher_name(std::string_view file) {
    return file == "tst-swap-miner" || file == "tst-swap-miner.exe" ||
           file == "tst-miner" || file == "tst-miner.exe";
}
} // namespace tst::naming
