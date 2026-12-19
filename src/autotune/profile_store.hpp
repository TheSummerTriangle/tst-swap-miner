// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "tst/autotune.hpp"

#include <span>

namespace tst::autotune::detail {

std::string fingerprint(const Hardware&, const Profile&, std::span<const Profile>, const Package&);
std::optional<std::size_t> load_profile(const std::filesystem::path&, std::string_view key,
                                        std::size_t candidates);
bool save_profile(const std::filesystem::path&, std::string_view key, std::size_t index);

} // namespace tst::autotune::detail
