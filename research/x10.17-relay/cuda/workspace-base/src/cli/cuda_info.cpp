// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
#include "tst/cuda_execution.hpp"
#include <iostream>
#include <string_view>

int main(int argc, char** argv) {
    if (argc == 1 || (argc == 2 && std::string_view(argv[1]) == "--help")) {
        std::cout << "Usage: tst-cuda-info --list [--memory]\n"
                     "--list: query NVIDIA identity/capabilities, without retaining a context.\n"
                     "--memory: additionally retain/release each primary context to query free VRAM.\n"
                     "No allocations, kernels or mining. Detection does not establish support.\n";
        return 0;
    }
    if (argc < 2 || argc > 3 || std::string_view(argv[1]) != "--list" ||
        (argc == 3 && std::string_view(argv[2]) != "--memory")) {
        std::cerr << "Invalid arguments; use --help\n"; return 2;
    }
    try {
        auto driver = tst::cuda::native_driver();
        const auto devices = tst::cuda::detect(*driver);
        std::cout << "devices=" << devices.size() << " mining_kernels=" << (tst::cuda::kernels_built() ? "built-unverified" : "not-built")
                  << " hardware_support=unverified\n";
        for (const auto& device : devices) {
            std::cout << "device=" << device.ordinal << " name=" << device.name << " pci=" << device.pci_bus_id
                      << " compute=" << device.compute_major << '.' << device.compute_minor
                      << " total_vram_bytes=" << device.total_memory_bytes << " multiprocessors=" << device.multiprocessors
                      << " warp_size=" << device.warp_size << " max_threads_per_block=" << device.max_threads_per_block << '\n';
            if (argc == 3) {
                auto cleanup = std::make_shared<tst::cuda::CleanupStatus>();
                {
                    tst::cuda::Session session(driver, device.ordinal, {}, {}, cleanup);
                    const auto memory = session.memory();
                    std::cout << "device=" << device.ordinal << " free_vram_bytes=" << memory.free_bytes
                              << " context_total_bytes=" << memory.total_bytes << '\n';
                }
                if (cleanup->failures.load()) {
                    std::cerr << "CUDA cleanup failed: native=" << cleanup->last_native_error.load() << '\n'; return 1;
                }
            }
        }
        return 0;
    } catch (const tst::cuda::Error& error) {
        std::cerr << tst::cuda::describe(error.code()) << ": " << error.what() << " native=" << error.native_code() << '\n';
        return 1;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
