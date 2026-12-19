// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
#pragma once
// Product naming transition: tst-miner -> tst-swap-miner (BRAND-001).
//
// Public name:   TST Swap Miner.
// Legacy names:  executable "tst-miner", per-user directory "tst-miner".
// Policy:        every established installation keeps working unchanged.
//   * A per-user directory named "tst-swap-miner" is used when it exists.
//   * Otherwise an existing legacy "tst-miner" directory is used.
//   * A fresh installation uses `fresh_installs_use_new_name`, which stays false
//     until the packaging rename ships, so documentation and scripts stay valid.
// Nothing is moved, copied or deleted automatically.
#include <filesystem>
#include <string_view>

namespace tst::naming {
inline constexpr std::string_view legacy_name = "tst-miner";
inline constexpr std::string_view new_name = "tst-swap-miner";
inline constexpr bool fresh_installs_use_new_name = true;

// Pick the application directory beneath a per-user base such as ~/.config.
inline std::filesystem::path application_directory(const std::filesystem::path& base) {
    if (base.empty()) return {};
    std::error_code ec;
    const auto preferred = base / std::string(new_name);
    if (std::filesystem::is_directory(preferred, ec)) return preferred;
    const auto legacy = base / std::string(legacy_name);
    if (std::filesystem::is_directory(legacy, ec)) return legacy;
    return fresh_installs_use_new_name ? preferred : legacy;
}

// True for either launcher file name, with or without the Windows suffix.
inline bool is_launcher_name(std::string_view file) {
    return file == "tst-swap-miner" || file == "tst-swap-miner.exe" ||
           file == "tst-miner" || file == "tst-miner.exe";
}
} // namespace tst::naming
