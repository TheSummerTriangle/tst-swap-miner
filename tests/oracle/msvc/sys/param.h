// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
// Test-only platform shim for the unmodified upstream portable_endian.h.
#pragma once
#if !defined(_MSC_VER) || !defined(_M_X64)
#error This oracle shim is only qualified for MSVC x64 (little endian)
#endif
#define LITTLE_ENDIAN 1234
#define BIG_ENDIAN 4321
#define PDP_ENDIAN 3412
#define BYTE_ORDER LITTLE_ENDIAN
