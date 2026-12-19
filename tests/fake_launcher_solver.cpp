// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

int main(int argc, char** argv) {
    const char* directory = std::getenv("TST_TEST_LOG_DIR");
    if (!directory || !*directory) return 0;
    const auto base = std::filesystem::path(argc > 0 ? argv[0] : "solver").filename().string();
    std::ofstream file(std::filesystem::path(directory) / (base + ".txt"),
                       std::ios::binary | std::ios::trunc);
    if (!file) return 2;
    file << "executable=" << base << '\n';
    const char* devices = std::getenv("TST_CONSTELLATION_DEVICES");
    file << "devices=" << (devices ? devices : "") << '\n';
    for (int i = 1; i < argc; ++i) file << "arg=" << argv[i] << '\n';
    return 0;
}
