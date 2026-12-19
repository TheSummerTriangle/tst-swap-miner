// rp043_msvc_compat.h - RP-043 build shim for the isolated SeedA TU.
// SPDX-License-Identifier: GPL-2.0-or-later
//
// The production X10.17 translation unit is swap_sm86.cu, which defines these
// MSVC compatibility macros before including mean_c29.cu. The RP-042 isolated
// SeedA TU includes cuckaroo.hpp/siphash.hpp directly and therefore needs the
// same definitions. This shim is pre-included for the standalone screen builds
// only; it does not touch the qualified source trees and the definitions affect
// host-side endian helpers only, not the device schedule.
#pragma once

#ifdef _MSC_VER
#define __builtin_prefetch(...) ((void)0)
#define PORTABLE_ENDIAN_H__
#define htole32(x) (x)
#define htole64(x) (x)
#define le32toh(x) (x)
#define le64toh(x) (x)
#endif
