// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
#pragma once

#include "aurel_installer.hpp"
#include "hardware.hpp"

namespace tst::aurel::installer {

inline Context detect_system_context() {
    Context context;
    context.architecture = host_architecture();
#ifndef _WIN32
    context.linux_supported = true;
#else
    context.linux_supported = false;
#endif
    context.driver_version = detect_driver_version();
    context.driver_stack = detect_driver_stack_name();
    const auto probe = tst::hardware::probe();
    context.driver_available = probe.driver_available &&
        probe.status == tst::hardware::ProbeStatus::ready;
    context.driver_api_text = tst::hardware::driver_api_version_text(probe);
    if (const auto* gpu = tst::hardware::primary_gpu(probe)) {
        context.gpu_available = true;
        context.gpu_name = gpu->name;
        context.pci = gpu->pci;
    }
    return context;
}

} // namespace tst::aurel::installer
