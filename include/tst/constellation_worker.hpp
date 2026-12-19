// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
#pragma once

#include "tst/stratum.hpp"

#include <functional>
#include <string_view>

namespace tst::constellation {

using WorkerPipelineFactory = std::function<tst::stratum::PoolPipeline(
    unsigned cpu_workers, std::string_view mem_mode, bool human)>;
using WorkerIdentityVerifier = std::function<bool(
    std::string_view uuid, std::string_view pci, std::string& error)>;

// Real solver worker IPC adapter for Constellation C2. The pipeline factory
// supplies the build-specific CUDA solver pipeline and the identity verifier
// proves the process-local CUDA GPU 0 matches the assigned physical identity;
// all JSON IPC, device identity binding, nonce-class cursor, heartbeat and
// candidate framing are shared across CMake and release-ship builds.
int run_solver_worker(int argc, char** argv, const WorkerPipelineFactory& factory,
                      const WorkerIdentityVerifier& verify_identity);

} // namespace tst::constellation
