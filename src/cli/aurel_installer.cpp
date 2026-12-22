// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
#include "aurel_installer.hpp"

#include "sha256.hpp"
#include "tst/naming.hpp"
#include "tst/config.hpp"
#include "yyjson.h"

#include <algorithm>
#include <atomic>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <system_error>

#ifdef _WIN32
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <arpa/inet.h>
#include <csignal>
#include <fcntl.h>
#include <poll.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace tst::aurel::installer {
namespace {
using Clock = std::chrono::steady_clock;

constexpr const char* kManifestName = "manifest.json";
constexpr std::uint64_t kMaxManifestBytes = 64 * 1024;
constexpr std::uint64_t kMaxHeaderScanBytes = 8 * 1024 * 1024;
constexpr std::uint64_t kMaxTarMemberBytes = 512ULL * 1024 * 1024;
constexpr std::uint64_t kMaxTarStreamBytes = 8ULL * 1024 * 1024 * 1024;
constexpr std::uint64_t kMaxTarEntries = 20000;
constexpr std::uint64_t kMaxListedFileBytes = 64 * 1024;
constexpr std::uint64_t kMaxArMembers = 64;
constexpr std::uint64_t kMaxDebEntries = 20000;
constexpr std::uint64_t kMaxDebSymlinkDepth = 8;
constexpr std::uint64_t kMaxPackageFilenameBytes = 255;

// NVIDIA's official repository signing identities, extracted from the
// distro-specific cuda-keyring_1.1-1_all.deb packages published by NVIDIA:
//   ubuntu2204 cuda-keyring sha256 d93190d50b98ad4699ff40f4f7af50f16a76dac3bb8da1eaaf366d47898ff8df
//   debian13 cuda-keyring sha256 d0d4ef986a44400f9db33c600ef33a985175e7cc63d805a10e1839c7a1e78f5f
// The keyring below contains both keys; verification additionally pins the
// exact primary fingerprints below and never downloads a key at runtime.
constexpr const char* kPinnedFingerprintLegacy = "EB693B3035CD5710E231E123A4B469963BF863CC";
constexpr const char* kPinnedFingerprintDebian13 = "02182E60104FCDC26EAE1B8597A5D4CB8793F200";
constexpr std::array<unsigned char, 2297> kPinnedNvidiaKeyring{{
    0x99, 0x02, 0x0d, 0x04, 0x62, 0x58, 0x9a, 0x51, 0x01, 0x10, 0x00, 0xba,
    0x9c, 0x99, 0x9e, 0xa8, 0x1c, 0x9e, 0x45, 0xe3, 0x3e, 0x31, 0x2c, 0xb8,
    0xa5, 0xa9, 0x40, 0x08, 0x29, 0xdf, 0x3a, 0x0e, 0x29, 0x3b, 0x17, 0xdf,
    0xae, 0xb9, 0x25, 0x77, 0x1c, 0xf8, 0x8e, 0xb0, 0xce, 0x64, 0xd2, 0xb8,
    0xab, 0xc2, 0x86, 0xf9, 0x96, 0xd7, 0xae, 0x47, 0x4f, 0xd1, 0xef, 0x6a,
    0x4c, 0x54, 0x6f, 0x67, 0x33, 0x7e, 0x03, 0xa2, 0x70, 0xdf, 0x24, 0x9f,
    0xa2, 0x22, 0x97, 0x44, 0x1c, 0x39, 0x97, 0x66, 0x69, 0xf3, 0x50, 0x18,
    0x92, 0x08, 0x55, 0xeb, 0x8d, 0x4e, 0xa5, 0x63, 0x63, 0x64, 0xec, 0x8b,
    0xb3, 0x22, 0x84, 0xb5, 0x24, 0xfd, 0x2d, 0x1d, 0x6d, 0xb4, 0x7b, 0xf5,
    0x64, 0x8e, 0xf5, 0xa6, 0x3f, 0x0d, 0x54, 0x6f, 0xc4, 0x9e, 0x98, 0xa6,
    0x64, 0xf3, 0x9b, 0x94, 0x42, 0x75, 0x3a, 0x98, 0x9b, 0x24, 0x90, 0x97,
    0x2e, 0xb6, 0xe7, 0xfa, 0xa7, 0x09, 0xf0, 0x93, 0x6e, 0x19, 0x34, 0x8a,
    0xea, 0xfd, 0x9a, 0x2c, 0x19, 0xa1, 0x47, 0xc5, 0x51, 0xfd, 0xa4, 0x89,
    0xa6, 0x69, 0x20, 0xed, 0xf1, 0x63, 0x70, 0x69, 0x25, 0xc1, 0xe4, 0xc8,
    0xf3, 0xe2, 0x1b, 0x8f, 0xbd, 0x87, 0xb9, 0x8f, 0x49, 0x44, 0x3f, 0xfe,
    0x76, 0xd5, 0x28, 0x4a, 0x1e, 0xf3, 0xd3, 0x7e, 0xe6, 0x5a, 0x8e, 0x7a,
    0x79, 0xed, 0x36, 0x94, 0xf1, 0x51, 0x0f, 0x4a, 0x47, 0x38, 0x40, 0x25,
    0x2d, 0x25, 0xf1, 0x14, 0xef, 0xd2, 0x0e, 0xa4, 0x55, 0x32, 0x17, 0x20,
    0x1e, 0x4d, 0x1a, 0xf2, 0xba, 0x02, 0x17, 0xef, 0x61, 0xe4, 0xd8, 0xbb,
    0x65, 0x4c, 0xb1, 0x94, 0x62, 0xbf, 0xb8, 0x79, 0x2a, 0x37, 0xb1, 0x03,
    0xfd, 0x4f, 0xc0, 0x4e, 0x91, 0x8a, 0x82, 0xf9, 0x38, 0xb7, 0x6d, 0xde,
    0x4e, 0x97, 0x51, 0x0b, 0xc1, 0x57, 0x02, 0x50, 0x59, 0x43, 0x27, 0xff,
    0xc6, 0x78, 0x50, 0x5e, 0xcc, 0x85, 0xff, 0x3e, 0xfe, 0x45, 0x5e, 0x42,
    0x2f, 0x4a, 0x35, 0xce, 0x4d, 0x4b, 0x2a, 0x0a, 0x3e, 0xe4, 0xad, 0xf6,
    0xe6, 0x46, 0xb9, 0xb9, 0x96, 0xfa, 0x25, 0x22, 0x2b, 0x10, 0xf5, 0x1a,
    0x08, 0xf1, 0x0c, 0x5e, 0xee, 0x84, 0x11, 0x8f, 0x33, 0x48, 0x59, 0xc2,
    0xad, 0x14, 0xbf, 0x56, 0x39, 0x1f, 0xbd, 0xcf, 0x55, 0x89, 0x86, 0x56,
    0xcc, 0x9d, 0xfc, 0xed, 0x64, 0xe3, 0x02, 0x13, 0x1d, 0x4b, 0xbc, 0x1d,
    0x3e, 0x67, 0x43, 0x5b, 0x0d, 0x80, 0x48, 0x65, 0x0f, 0xe0, 0x5a, 0xdf,
    0x0a, 0x2a, 0xde, 0x49, 0x98, 0x85, 0x5f, 0xe6, 0x40, 0x3a, 0xca, 0x4a,
    0xa5, 0x97, 0x61, 0xd0, 0xfe, 0x62, 0x47, 0x95, 0xd2, 0xc7, 0x5e, 0x17,
    0x0e, 0xdd, 0xe3, 0x34, 0xad, 0x84, 0x41, 0x06, 0xe8, 0x68, 0x90, 0x03,
    0xba, 0xa9, 0x2c, 0x22, 0xd6, 0xad, 0x38, 0x46, 0x0d, 0xbb, 0x82, 0x6c,
    0x09, 0xb7, 0x36, 0xe2, 0xba, 0x09, 0xbc, 0x9b, 0x46, 0x86, 0x98, 0xd3,
    0x9e, 0xad, 0x7f, 0x77, 0x2a, 0x32, 0xe8, 0xae, 0x37, 0xdd, 0xa7, 0xd4,
    0xd0, 0x34, 0xb6, 0x64, 0xf2, 0xed, 0x84, 0xba, 0x46, 0xa9, 0xec, 0x8a,
    0x30, 0xa3, 0x58, 0xed, 0xad, 0x96, 0x8f, 0x18, 0x51, 0x98, 0x24, 0xae,
    0xe5, 0x9a, 0x24, 0xfd, 0xf1, 0x8a, 0x70, 0xee, 0xb6, 0x5c, 0x5f, 0x1a,
    0xdd, 0xe4, 0xa3, 0xe0, 0xdc, 0xc2, 0x46, 0xff, 0x0b, 0x33, 0xa9, 0x86,
    0xd4, 0xe7, 0xa4, 0xcf, 0xa6, 0x73, 0xfa, 0xd7, 0x71, 0x1e, 0x0d, 0x7d,
    0xb9, 0xf1, 0xce, 0xd1, 0xeb, 0x7b, 0x00, 0xa1, 0x39, 0xab, 0xee, 0x55,
    0x8c, 0x4e, 0x37, 0xf1, 0x7a, 0x65, 0xe1, 0x45, 0x9b, 0x33, 0xf5, 0x68,
    0x8f, 0xa5, 0x4f, 0x27, 0xdb, 0xb3, 0xcb, 0x00, 0xdc, 0x9d, 0x95, 0xe9,
    0x78, 0xea, 0x9e, 0x4d, 0x08, 0x76, 0xa5, 0x00, 0x11, 0x01, 0x00, 0x01,
    0xb4, 0x20, 0x63, 0x75, 0x64, 0x61, 0x74, 0x6f, 0x6f, 0x6c, 0x73, 0x20,
    0x3c, 0x63, 0x75, 0x64, 0x61, 0x74, 0x6f, 0x6f, 0x6c, 0x73, 0x40, 0x6e,
    0x76, 0x69, 0x64, 0x69, 0x61, 0x2e, 0x63, 0x6f, 0x6d, 0x3e, 0x89, 0x02,
    0x39, 0x04, 0x13, 0x01, 0x02, 0x00, 0x23, 0x05, 0x02, 0x62, 0x58, 0x9a,
    0x51, 0x02, 0x1b, 0x03, 0x07, 0x0b, 0x09, 0x08, 0x07, 0x03, 0x02, 0x01,
    0x06, 0x15, 0x08, 0x02, 0x09, 0x0a, 0x0b, 0x04, 0x16, 0x02, 0x03, 0x01,
    0x02, 0x1e, 0x01, 0x02, 0x17, 0x80, 0x00, 0x0a, 0x09, 0x10, 0xa4, 0xb4,
    0x69, 0x96, 0x3b, 0xf8, 0x63, 0xcc, 0xd7, 0x2e, 0x10, 0x00, 0xb2, 0xa1,
    0x06, 0xa4, 0xa8, 0xce, 0xb6, 0x1b, 0x7b, 0x7e, 0x35, 0x42, 0xee, 0xd2,
    0xcb, 0x11, 0xd0, 0x82, 0x34, 0x42, 0x1a, 0x2e, 0x18, 0x84, 0x8d, 0xdb,
    0x1c, 0x23, 0x23, 0xe4, 0x5e, 0xaf, 0x10, 0xe1, 0xe7, 0xc2, 0x21, 0x47,
    0xe9, 0x89, 0x85, 0x93, 0x10, 0x98, 0xb6, 0xa7, 0x06, 0x8d, 0xc6, 0xba,
    0x8b, 0x0e, 0xdc, 0x09, 0x83, 0x28, 0xc3, 0xf8, 0x60, 0x28, 0xb0, 0x0f,
    0xc2, 0x4c, 0x12, 0x27, 0xce, 0x04, 0x62, 0x91, 0x8b, 0x5b, 0x1e, 0xb6,
    0xfb, 0x6d, 0x2b, 0x30, 0xce, 0x0e, 0xb9, 0x9c, 0x1a, 0xb9, 0x25, 0x1c,
    0x63, 0xf9, 0x04, 0xd9, 0x68, 0x27, 0x43, 0xbe, 0x33, 0x6e, 0x1d, 0xfe,
    0x30, 0x7b, 0x39, 0xeb, 0x39, 0xed, 0x24, 0x57, 0xc9, 0xf4, 0x6f, 0x8d,
    0x62, 0x27, 0x6f, 0xc0, 0x35, 0x9e, 0x66, 0x7e, 0x47, 0x23, 0x34, 0x78,
    0x0a, 0xdc, 0x5a, 0xc5, 0x18, 0x29, 0x8b, 0x29, 0x20, 0xd2, 0xcd, 0xe9,
    0xb3, 0xa5, 0xf4, 0x53, 0xeb, 0xee, 0x55, 0xc2, 0xe7, 0xba, 0xd0, 0x45,
    0xee, 0xbf, 0x35, 0x6a, 0xcb, 0x6f, 0x95, 0x54, 0x04, 0x44, 0x56, 0xdc,
    0x7b, 0xfe, 0x8a, 0xa8, 0x72, 0xbe, 0xca, 0x3f, 0x38, 0xdd, 0x0a, 0xe1,
    0x6f, 0x72, 0x44, 0xa2, 0x55, 0x28, 0x38, 0x44, 0xca, 0xd3, 0xa9, 0xc3,
    0xdb, 0x96, 0xd5, 0xb6, 0x70, 0x31, 0x7b, 0x44, 0x04, 0xc8, 0x0f, 0x74,
    0xf4, 0xca, 0x51, 0x34, 0xb7, 0xd1, 0xe8, 0x17, 0x63, 0x3e, 0x9c, 0x6a,
    0x86, 0x98, 0x43, 0x70, 0xc3, 0xa1, 0x25, 0xfc, 0xae, 0x6c, 0x0a, 0xe8,
    0x41, 0x4c, 0x46, 0xff, 0xb4, 0xbe, 0x63, 0x0f, 0xa6, 0xb4, 0x4a, 0x87,
    0xac, 0xbf, 0xdd, 0xcf, 0xd8, 0x84, 0x62, 0xaa, 0x1d, 0x62, 0x24, 0xa8,
    0xcd, 0xf8, 0xb4, 0x6f, 0xe1, 0xc5, 0x23, 0x9f, 0x6c, 0x46, 0x44, 0xdf,
    0x38, 0x10, 0xc1, 0xc1, 0xbd, 0xe4, 0x70, 0x04, 0x44, 0xc7, 0x09, 0xef,
    0x2c, 0x99, 0xaa, 0x8a, 0x38, 0x95, 0xa9, 0x69, 0x28, 0x27, 0x71, 0xfa,
    0xee, 0x80, 0x34, 0x5c, 0x93, 0x76, 0x9d, 0xe9, 0x6e, 0x73, 0x0f, 0x80,
    0x1d, 0xbf, 0x89, 0xb7, 0xd0, 0x56, 0x8f, 0x2c, 0xca, 0x5a, 0x52, 0xc5,
    0x0e, 0x75, 0x47, 0x74, 0x68, 0x9c, 0xc9, 0x12, 0x74, 0x23, 0xcc, 0xaa,
    0x8b, 0x7d, 0xb0, 0xf2, 0x11, 0x9e, 0x5e, 0x6b, 0xb7, 0xb5, 0x4e, 0x7c,
    0x55, 0x62, 0x6b, 0x91, 0x71, 0x17, 0x69, 0xd0, 0x5f, 0xb6, 0x67, 0x22,
    0xa5, 0xe9, 0x9b, 0xea, 0x86, 0x7f, 0xaf, 0x94, 0x82, 0x91, 0x6e, 0xa4,
    0xc6, 0xbd, 0x8f, 0xb0, 0xd5, 0x9c, 0x26, 0x87, 0x9b, 0x51, 0xdc, 0xa7,
    0xc8, 0xe4, 0x06, 0x6d, 0x5c, 0x29, 0x32, 0xd2, 0x40, 0x9e, 0x33, 0x98,
    0xa7, 0x43, 0x9b, 0x28, 0xe0, 0x0d, 0x6d, 0xc2, 0x20, 0xfa, 0xdb, 0x22,
    0x93, 0x20, 0x88, 0x3b, 0x94, 0xe2, 0x63, 0x70, 0x03, 0x6c, 0x10, 0xcf,
    0x09, 0xe6, 0x4a, 0xf3, 0x17, 0x5c, 0xba, 0x05, 0xe8, 0x5b, 0x95, 0x85,
    0xc0, 0x00, 0x86, 0x0b, 0x4c, 0xfe, 0x0a, 0x7d, 0x26, 0xb7, 0x0f, 0x33,
    0xdd, 0x51, 0x88, 0x3c, 0x03, 0x12, 0x09, 0x89, 0x8b, 0xba, 0xc8, 0x16,
    0xb7, 0x6f, 0x84, 0xa6, 0x29, 0x30, 0xac, 0xfd, 0xa2, 0x9c, 0xda, 0x79,
    0x3d, 0xcf, 0x98, 0x75, 0xcc, 0xd1, 0x02, 0xc6, 0xb8, 0xb3, 0x7d, 0x09,
    0xa7, 0x2b, 0xff, 0x50, 0x71, 0x06, 0xe4, 0xff, 0x46, 0x2a, 0x7b, 0xe8,
    0x7d, 0xac, 0x49, 0x82, 0x75, 0x39, 0xea, 0x52, 0x48, 0x44, 0xfc, 0xc5,
    0x88, 0x25, 0x06, 0xcb, 0xa7, 0x15, 0x23, 0x41, 0x6a, 0xef, 0xbe, 0xd7,
    0xfc, 0xc1, 0x35, 0x2b, 0xa0, 0x3f, 0x6f, 0x36, 0x78, 0xbd, 0x16, 0x0d,
    0xc7, 0xca, 0xd4, 0x99, 0x51, 0x39, 0x99, 0x02, 0x0d, 0x04, 0x68, 0x9f,
    0x54, 0x4f, 0x01, 0x10, 0x00, 0xbd, 0xdc, 0x26, 0xf8, 0x78, 0x8b, 0x73,
    0x70, 0x6b, 0x62, 0xb8, 0xc1, 0xe4, 0x6b, 0xb2, 0xdf, 0x66, 0x25, 0x09,
    0x72, 0xd1, 0x7a, 0x2e, 0x2c, 0x0e, 0x1b, 0xf8, 0x06, 0x6d, 0x97, 0x87,
    0xcc, 0xdf, 0x3f, 0xa4, 0x68, 0x3f, 0xeb, 0x64, 0xed, 0xc7, 0x2d, 0x31,
    0x11, 0x69, 0x7b, 0x00, 0x28, 0x6d, 0x99, 0x07, 0xc7, 0xe5, 0xbd, 0x7e,
    0x4a, 0xf9, 0x4c, 0xb3, 0x46, 0x5c, 0x88, 0xdd, 0x04, 0xd8, 0xb5, 0x11,
    0x6a, 0x7b, 0x60, 0xc3, 0xcb, 0x07, 0xfb, 0x8b, 0xfc, 0x7f, 0x57, 0x04,
    0x6b, 0x4f, 0xf3, 0x10, 0x67, 0xab, 0xce, 0x63, 0x45, 0x96, 0x97, 0x63,
    0x3d, 0x28, 0x6f, 0x90, 0xf8, 0x43, 0xdd, 0xb5, 0x5c, 0x86, 0xb7, 0x8d,
    0xf8, 0x3d, 0x26, 0x2b, 0xf8, 0xe1, 0x86, 0x4f, 0x03, 0x8c, 0x9b, 0x60,
    0x65, 0x39, 0xf6, 0x0e, 0xc0, 0x1a, 0x2a, 0xae, 0xf7, 0x85, 0x52, 0xe5,
    0x74, 0xcd, 0x98, 0x48, 0x53, 0xb7, 0x9f, 0xfe, 0x73, 0x81, 0xea, 0xa1,
    0x4e, 0x75, 0x18, 0xd0, 0x2d, 0x73, 0xfb, 0x6a, 0x2f, 0x32, 0xbe, 0x45,
    0x0a, 0xd4, 0x52, 0x44, 0x5c, 0xf1, 0x97, 0xa4, 0x31, 0xdd, 0x77, 0xb3,
    0x5a, 0x33, 0x33, 0xab, 0x02, 0x71, 0xfb, 0x18, 0x69, 0x67, 0x47, 0x2a,
    0x5c, 0xc8, 0x0c, 0xb7, 0x43, 0xe8, 0x7f, 0x75, 0x47, 0xec, 0x5b, 0x90,
    0xc9, 0x6b, 0xbd, 0xec, 0x76, 0xe1, 0x69, 0x92, 0x55, 0x54, 0x1c, 0xe5,
    0xab, 0x28, 0x37, 0xd3, 0x1a, 0xcc, 0xa5, 0xe0, 0xef, 0xdd, 0x1e, 0x1b,
    0x8f, 0x06, 0x34, 0xc2, 0x16, 0x9c, 0x6c, 0xff, 0xd9, 0x37, 0x10, 0x97,
    0xb6, 0x4a, 0xa0, 0x22, 0xd4, 0x34, 0xd8, 0xbe, 0xed, 0xa3, 0xed, 0xdd,
    0xa0, 0xd7, 0x48, 0x64, 0xf2, 0x7c, 0xad, 0x17, 0x8c, 0xe5, 0x40, 0x10,
    0x7d, 0xad, 0xeb, 0x12, 0x35, 0x0f, 0x11, 0xd0, 0x67, 0xdd, 0x09, 0xe4,
    0xbc, 0x61, 0x4e, 0xbe, 0xfd, 0x08, 0x5d, 0x70, 0xea, 0xb6, 0x9e, 0x63,
    0x42, 0x16, 0x02, 0xe9, 0xd1, 0x00, 0x9f, 0x18, 0xf5, 0x42, 0x47, 0x1b,
    0xe5, 0xb0, 0x8a, 0xd4, 0x6f, 0x60, 0xe8, 0xe0, 0x79, 0x12, 0xf7, 0x35,
    0xb6, 0xcf, 0x6e, 0x5b, 0x5f, 0xa3, 0xaf, 0xc2, 0x4f, 0xf2, 0x5f, 0xd8,
    0x60, 0xd7, 0xa9, 0x04, 0x26, 0xc8, 0x5d, 0xab, 0xae, 0x61, 0x38, 0xf6,
    0x7f, 0xdf, 0x1d, 0x3b, 0x61, 0x72, 0x90, 0xb7, 0xee, 0x19, 0x0e, 0xc4,
    0x2e, 0x77, 0xb8, 0xbc, 0x2a, 0x48, 0xdb, 0xee, 0x55, 0xa7, 0x82, 0x6a,
    0x9f, 0x29, 0xc9, 0x3c, 0x0d, 0x0a, 0x7a, 0xf0, 0x3b, 0x8d, 0xcd, 0xc7,
    0x58, 0x4d, 0x2c, 0x84, 0xf3, 0x20, 0x11, 0xaf, 0xc2, 0xc6, 0x2d, 0x8e,
    0xd9, 0xb3, 0x5f, 0xd2, 0xa7, 0x61, 0x41, 0x84, 0xe5, 0x5c, 0x52, 0x49,
    0x55, 0x88, 0xa0, 0x77, 0x86, 0x93, 0x9c, 0x39, 0x45, 0x4f, 0x8a, 0x66,
    0xac, 0x8c, 0x97, 0xe6, 0xbb, 0x1e, 0x4c, 0xa0, 0x80, 0x0e, 0x4a, 0xa0,
    0x39, 0xa8, 0x19, 0x6c, 0xe2, 0x57, 0x2e, 0xdd, 0x8a, 0xda, 0x6d, 0x2c,
    0x41, 0x53, 0x53, 0x57, 0x07, 0xcf, 0xa6, 0x31, 0x18, 0xbc, 0x9a, 0xe8,
    0x15, 0x31, 0x4f, 0x3f, 0x36, 0x24, 0xde, 0x7e, 0x1d, 0x20, 0x97, 0xc8,
    0xb5, 0x2e, 0x47, 0xe4, 0x31, 0x3c, 0x4c, 0xb6, 0xb5, 0xc7, 0x87, 0xf0,
    0x64, 0x59, 0x4c, 0xf5, 0x76, 0x8f, 0x1d, 0xb2, 0x60, 0xe4, 0x62, 0xcd,
    0xd1, 0x5c, 0x81, 0x5a, 0xbb, 0x5c, 0x71, 0x77, 0x46, 0xf7, 0xf0, 0x7f,
    0x88, 0x8a, 0x04, 0x52, 0x33, 0x6e, 0x10, 0x81, 0x27, 0x4f, 0xe1, 0x3d,
    0xcf, 0xab, 0x35, 0x06, 0xa7, 0xe3, 0xdc, 0xdc, 0xc2, 0x30, 0x95, 0xce,
    0xd6, 0xff, 0xcb, 0x5a, 0x6f, 0x53, 0x9e, 0xda, 0xd1, 0xce, 0x02, 0x85,
    0xad, 0x00, 0x11, 0x01, 0x00, 0x01, 0xb4, 0x31, 0x4b, 0x69, 0x74, 0x6d,
    0x61, 0x6b, 0x65, 0x72, 0x20, 0x28, 0x44, 0x65, 0x62, 0x69, 0x61, 0x6e,
    0x20, 0x31, 0x33, 0x20, 0x54, 0x72, 0x69, 0x78, 0x69, 0x65, 0x29, 0x20,
    0x3c, 0x6b, 0x69, 0x74, 0x6d, 0x61, 0x6b, 0x65, 0x72, 0x40, 0x6e, 0x76,
    0x69, 0x64, 0x69, 0x61, 0x2e, 0x63, 0x6f, 0x6d, 0x3e, 0x89, 0x02, 0x45,
    0x04, 0x13, 0x01, 0x08, 0x00, 0x2f, 0x16, 0x21, 0x04, 0x02, 0x18, 0x2e,
    0x60, 0x10, 0x4f, 0xcd, 0xc2, 0x6e, 0xae, 0x1b, 0x85, 0x97, 0xa5, 0xd4,
    0xcb, 0x87, 0x93, 0xf2, 0x00, 0x05, 0x02, 0x68, 0x9f, 0x54, 0x4f, 0x02,
    0x1b, 0x2f, 0x02, 0x0b, 0x09, 0x02, 0x15, 0x0a, 0x02, 0x16, 0x02, 0x02,
    0x1e, 0x05, 0x02, 0x17, 0x80, 0x00, 0x0a, 0x09, 0x10, 0x97, 0xa5, 0xd4,
    0xcb, 0x87, 0x93, 0xf2, 0x00, 0x5f, 0xf8, 0x0f, 0xfd, 0x12, 0x86, 0x4a,
    0x69, 0x63, 0x52, 0xd2, 0x66, 0xce, 0xe6, 0x25, 0x75, 0x5c, 0x59, 0xe1,
    0xa8, 0x6a, 0x92, 0xd1, 0x16, 0xc7, 0xbb, 0x65, 0x57, 0x18, 0x5e, 0x65,
    0x34, 0x7c, 0xcf, 0xcb, 0x6b, 0xa4, 0x9a, 0x2b, 0xda, 0x39, 0x88, 0x67,
    0x0a, 0x0d, 0xd6, 0x09, 0x7c, 0xd4, 0x3e, 0xf8, 0x4d, 0xb0, 0x09, 0x32,
    0x54, 0x1d, 0x96, 0x5d, 0xac, 0x0c, 0xbd, 0xb1, 0xa5, 0x53, 0x5a, 0xa4,
    0xfa, 0xf5, 0x12, 0x17, 0xe9, 0x97, 0x28, 0x2f, 0xad, 0xae, 0x1f, 0x1e,
    0x47, 0xd1, 0xfa, 0x9c, 0x2c, 0xec, 0x7c, 0xb4, 0x68, 0xdf, 0xe2, 0x3b,
    0x9f, 0x98, 0x8c, 0x3a, 0x26, 0x31, 0x36, 0xff, 0x78, 0x8c, 0x74, 0xbe,
    0x85, 0x9a, 0xad, 0x38, 0x0f, 0x22, 0x28, 0x32, 0xe4, 0x51, 0xf0, 0xb2,
    0x1e, 0x74, 0x5c, 0x48, 0x2a, 0x6e, 0x68, 0x4c, 0xe1, 0x4f, 0x58, 0x4e,
    0xca, 0xca, 0x7f, 0x5d, 0x33, 0x33, 0x08, 0x21, 0x2f, 0xa0, 0x4c, 0x88,
    0xa8, 0x9c, 0x5c, 0x8c, 0x2b, 0x42, 0x72, 0x4e, 0x7d, 0x34, 0x8a, 0x5d,
    0xe2, 0xe9, 0x57, 0x60, 0xc4, 0xec, 0x7b, 0x94, 0x8c, 0xf8, 0xb3, 0xcf,
    0xba, 0x3b, 0x73, 0x34, 0x9a, 0x7d, 0xf6, 0xe8, 0xdc, 0x56, 0x91, 0xd2,
    0xe1, 0x39, 0xa4, 0xf9, 0x15, 0xc7, 0x2a, 0x90, 0x24, 0xe3, 0x24, 0x2d,
    0x1c, 0xd7, 0x98, 0xe9, 0x37, 0xac, 0x7b, 0x31, 0xd9, 0xfb, 0x74, 0xe6,
    0x61, 0xc1, 0x92, 0xc6, 0x01, 0xab, 0x90, 0xcf, 0x51, 0x8e, 0x66, 0x52,
    0x84, 0xb3, 0xb1, 0x01, 0x13, 0x66, 0xab, 0xe5, 0xf5, 0x67, 0xe9, 0x60,
    0x09, 0xef, 0xcc, 0x8f, 0xd2, 0xa0, 0x31, 0xa5, 0x1f, 0x98, 0x74, 0x8b,
    0xfe, 0xf9, 0xfa, 0xf5, 0xb5, 0x7a, 0x43, 0x57, 0x66, 0x61, 0x5e, 0x73,
    0xf8, 0x6a, 0xfd, 0x21, 0xbe, 0xca, 0x2d, 0x71, 0x66, 0x96, 0x1c, 0x6e,
    0x70, 0xbd, 0x21, 0x51, 0xbf, 0x45, 0xe2, 0x11, 0xfb, 0x40, 0x2d, 0x44,
    0x25, 0x8f, 0x73, 0xa0, 0x66, 0x3f, 0x45, 0x16, 0x7c, 0xe3, 0x4f, 0xd9,
    0x9d, 0x06, 0x80, 0x88, 0x5e, 0xf7, 0x4a, 0xbd, 0xf7, 0xda, 0x1f, 0x2f,
    0xb1, 0x02, 0x26, 0xd8, 0x8f, 0x0a, 0x98, 0x76, 0x7e, 0xd6, 0xed, 0x3a,
    0x7b, 0xdb, 0xf6, 0xf3, 0x23, 0x8a, 0x76, 0xf7, 0x30, 0x65, 0x8a, 0x04,
    0x9a, 0xfb, 0x62, 0x73, 0x6d, 0xd2, 0x31, 0x57, 0x27, 0xb4, 0x26, 0x42,
    0x2a, 0xa2, 0xea, 0x95, 0x1d, 0x68, 0xaf, 0x2f, 0x3b, 0x6e, 0x9c, 0x69,
    0x5c, 0xa4, 0xa6, 0x68, 0x68, 0x10, 0x20, 0x03, 0xfe, 0x8e, 0xcb, 0xf4,
    0x91, 0x3f, 0x87, 0x44, 0x91, 0xd0, 0xfe, 0x73, 0x89, 0x2f, 0x01, 0x59,
    0x02, 0xa7, 0xc9, 0x29, 0x69, 0xd8, 0xf5, 0x11, 0x1d, 0x3b, 0xb0, 0xb2,
    0xff, 0xb5, 0x0e, 0x79, 0xf9, 0xd3, 0x6c, 0xd5, 0x7b, 0xcb, 0x31, 0x04,
    0xa7, 0xe0, 0x19, 0xab, 0xb0, 0xa7, 0x11, 0x8e, 0xee, 0xe8, 0x4c, 0xc8,
    0x21, 0xb8, 0xf1, 0xb7, 0xa8, 0x39, 0x42, 0x35, 0x75, 0xc1, 0xc0, 0x8e,
    0x05, 0x55, 0xe4, 0x81, 0x66, 0x98, 0xd8, 0xa9, 0xb1, 0x89, 0x9c, 0x89,
    0x54, 0x3b, 0x5f, 0xf9, 0xa9, 0x6a, 0x3b, 0xbf, 0x0f, 0x0d, 0x77, 0x4c,
    0x9c, 0x34, 0x5d, 0x2b, 0x4a, 0x6a, 0x14, 0xfa, 0xf1, 0xd1, 0xb2, 0xc6,
    0x34, 0xbe, 0x18, 0x9f, 0xd1, 0xdc, 0xfd, 0x2b, 0xee, 0x7d, 0x77, 0x88,
    0xfe, 0xd2, 0x6b, 0xf5, 0x13, 0x4c, 0xae, 0x30, 0x6f, 0x1b, 0x40, 0xb5,
    0x55, 0x56, 0x61, 0xed, 0x92, 0x22, 0x32, 0xc5, 0xe4, 0x77, 0x4e, 0xec,
    0x7a, 0xd4, 0x04, 0x1b, 0x56, 0x3a, 0xe7, 0xf1, 0x84, 0x10, 0x32, 0x65,
    0xad, 0x25, 0x19, 0xa9, 0x06, 0x51, 0x42, 0x3b, 0xf5, 0x31, 0xa0, 0x44,
    0x95, 0x60, 0x11, 0xeb, 0x14,
}};

std::string lower_ascii(std::string value) {
    for (auto& ch : value)
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch + ('a' - 'A'));
    return value;
}

bool all_hex(std::string_view text, std::size_t length, bool require_lower = false) {
    if (text.size() != length) return false;
    for (const char c : text) {
        const bool digit = c >= '0' && c <= '9';
        const bool lower = c >= 'a' && c <= 'f';
        const bool upper = !require_lower && c >= 'A' && c <= 'F';
        if (!digit && !lower && !upper) return false;
    }
    return true;
}

bool valid_driver_version(std::string_view value) {
    if (value.empty() || value.size() > 32) return false;
    bool have_dot = false;
    bool digit = false;
    for (const char c : value) {
        if (c >= '0' && c <= '9') { digit = true; continue; }
        if (c == '.') {
            if (!digit) return false;
            have_dot = true;
            digit = false;
            continue;
        }
        return false;
    }
    return digit && have_dot;
}

bool valid_architecture(std::string_view value) {
    return value == "x86_64" || value == "aarch64";
}

std::string trim(std::string_view text) {
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t' || text.front() == '\r'))
        text.remove_prefix(1);
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\r'))
        text.remove_suffix(1);
    return std::string(text);
}

std::string strip_quotes(std::string value) {
    if (value.size() >= 2 &&
        ((value.front() == '"' && value.back() == '"') || (value.front() == '\'' && value.back() == '\'')))
        return value.substr(1, value.size() - 2);
    return value;
}

#ifndef _WIN32
struct Fd {
    int value = -1;
    Fd() = default;
    explicit Fd(int fd) : value(fd) {}
    ~Fd() { reset(); }
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    Fd(Fd&& other) noexcept : value(other.value) { other.value = -1; }
    Fd& operator=(Fd&& other) noexcept {
        if (this != &other) { reset(); value = other.value; other.value = -1; }
        return *this;
    }
    void reset(int replacement = -1) {
        if (value >= 0) ::close(value);
        value = replacement;
    }
    void release() { value = -1; }
};

bool trusted_directory(const std::filesystem::path& path, bool require_user_owner,
                       std::string& error) {
    const auto text = path.string();
    if (text.empty() || text[0] != '/') {
        error = "path is not absolute";
        return false;
    }
    struct stat st {};
    if (::lstat(text.c_str(), &st) != 0) {
        error = std::string("cannot inspect path: ") + std::strerror(errno);
        return false;
    }
    if (!S_ISDIR(st.st_mode)) {
        error = "path component is not a directory";
        return false;
    }
    if (S_ISLNK(st.st_mode)) {
        error = "path component is a symlink";
        return false;
    }
    const auto euid = ::geteuid();
    if (require_user_owner) {
        if (st.st_uid != euid) {
            error = "directory is not owned by the current user";
            return false;
        }
    } else if (st.st_uid != euid && st.st_uid != 0) {
        error = "directory is not owned by the current user or root";
        return false;
    }
    if ((st.st_mode & (S_IWGRP | S_IWOTH)) != 0 && !(st.st_uid == 0 && (st.st_mode & S_ISVTX))) {
        error = "directory is group/world writable";
        return false;
    }
    return true;
}

bool validate_ancestors(const std::filesystem::path& path, bool include_leaf,
                        std::string& error) {
    std::vector<std::filesystem::path> parts;
    for (const auto& part : path) parts.push_back(part);
    if (parts.empty() || parts.front().string() != "/") {
        error = "path is not absolute";
        return false;
    }
    std::filesystem::path current = "/";
    for (std::size_t i = 0; i < parts.size(); ++i) {
        if (parts[i] == "/") continue;
        current /= parts[i];
        const bool leaf = i + 1 == parts.size();
        if (!include_leaf && leaf) break;
        struct stat st {};
        if (::lstat(current.c_str(), &st) != 0) {
            if (errno == ENOENT) return true;
            error = std::string("cannot inspect path component: ") + std::strerror(errno);
            return false;
        }
        if (!S_ISDIR(st.st_mode)) {
            error = "path component is not a directory";
            return false;
        }
        const auto euid = ::geteuid();
        if (st.st_uid != euid && st.st_uid != 0) {
            error = "path component is not owned by the current user or root";
            return false;
        }
        if ((st.st_mode & (S_IWGRP | S_IWOTH)) != 0 &&
            !(st.st_uid == 0 && (st.st_mode & S_ISVTX))) {
            error = "path component is group/world writable";
            return false;
        }
    }
    return true;
}

bool ensure_private_directory(const std::filesystem::path& path, std::string& error) {
    if (path.empty()) {
        error = "private directory path is empty";
        return false;
    }
    if (!validate_ancestors(path, false, error)) return false;
    std::filesystem::path current = "/";
    for (const auto& part : path) {
        if (part == "/") continue;
        current /= part;
        struct stat st {};
        if (::lstat(current.c_str(), &st) == 0) {
            if (S_ISLNK(st.st_mode)) {
                error = "private directory path contains a symlink";
                return false;
            }
            if (!S_ISDIR(st.st_mode)) {
                error = "private directory path contains a non-directory";
                return false;
            }
            const auto euid = ::geteuid();
            if (st.st_uid != euid && st.st_uid != 0) {
                error = "private directory path is not owned by the current user";
                return false;
            }
            if ((st.st_mode & (S_IWGRP | S_IWOTH)) != 0 &&
                !(st.st_uid == 0 && (st.st_mode & S_ISVTX))) {
                error = "private directory path is group/world writable";
                return false;
            }
            continue;
        }
        if (errno != ENOENT) {
            error = std::string("cannot inspect private directory: ") + std::strerror(errno);
            return false;
        }
        if (::mkdir(current.c_str(), 0700) != 0) {
            if (errno == EEXIST) continue;
            error = std::string("cannot create private directory: ") + std::strerror(errno);
            return false;
        }
    }
    if (!trusted_directory(path, true, error)) return false;
    return true;
}

bool open_secure_regular(const std::filesystem::path& path, Fd& out, struct stat& st,
                         std::string& error, bool allow_root_owner = true) {
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) {
        error = std::string("cannot open private file: ") + std::strerror(errno);
        return false;
    }
    Fd guard(fd);
    if (::fstat(fd, &st) != 0) {
        error = std::string("cannot inspect private file: ") + std::strerror(errno);
        return false;
    }
    if (!S_ISREG(st.st_mode)) {
        error = "private path is not a regular file";
        return false;
    }
    const auto euid = ::geteuid();
    if (st.st_uid != euid && !(allow_root_owner && st.st_uid == 0)) {
        error = "private file is not owned by the current user";
        return false;
    }
    if ((st.st_mode & (S_IWGRP | S_IWOTH)) != 0) {
        error = "private file is group/world writable";
        return false;
    }
    out = std::move(guard);
    return true;
}

bool read_secure_file(const std::filesystem::path& path, std::uint64_t max_bytes,
                      std::string& contents, std::string& error) {
    Fd fd;
    struct stat st {};
    if (!open_secure_regular(path, fd, st, error)) return false;
    if (st.st_size < 0 || static_cast<std::uint64_t>(st.st_size) > max_bytes) {
        error = "private file exceeds size bound";
        return false;
    }
    contents.assign(static_cast<std::size_t>(st.st_size), '\0');
    std::size_t offset = 0;
    while (offset < contents.size()) {
        const auto n = ::read(fd.value, contents.data() + offset, contents.size() - offset);
        if (n > 0) { offset += static_cast<std::size_t>(n); continue; }
        if (n < 0 && errno == EINTR) continue;
        error = n == 0 ? "private file was truncated" : std::string("cannot read private file: ") + std::strerror(errno);
        return false;
    }
    return true;
}

bool write_new_file(const std::filesystem::path& path, std::string_view data, mode_t mode,
                    std::string& error) {
    const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW,
                          mode);
    if (fd < 0) {
        error = std::string("cannot create private file: ") + std::strerror(errno);
        return false;
    }
    Fd guard(fd);
    std::size_t offset = 0;
    while (offset < data.size()) {
        const auto n = ::write(fd, data.data() + offset, data.size() - offset);
        if (n > 0) { offset += static_cast<std::size_t>(n); continue; }
        if (n < 0 && errno == EINTR) continue;
        error = std::string("cannot write private file: ") + std::strerror(errno);
        ::unlink(path.c_str());
        return false;
    }
    if (::fsync(fd) != 0) {
        error = std::string("cannot sync private file: ") + std::strerror(errno);
        ::unlink(path.c_str());
        return false;
    }
    return true;
}

bool fsync_directory(const std::filesystem::path& path, std::string& error) {
    const int fd = ::open(path.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) {
        error = std::string("cannot open directory for sync: ") + std::strerror(errno);
        return false;
    }
    Fd guard(fd);
    if (::fsync(fd) != 0) {
        error = std::string("cannot sync directory: ") + std::strerror(errno);
        return false;
    }
    return true;
}

bool write_atomic_file(const std::filesystem::path& path, std::string_view data, mode_t mode,
                       std::string& error) {
    static std::atomic<std::uint64_t> sequence{0};
    const auto tmp = path.string() + ".tmp." + std::to_string(static_cast<long long>(::getpid())) +
        "." + std::to_string(sequence.fetch_add(1, std::memory_order_relaxed) + 1);
    if (!write_new_file(tmp, data, mode, error)) return false;
    if (::rename(tmp.c_str(), path.c_str()) != 0) {
        error = std::string("cannot replace private file: ") + std::strerror(errno);
        ::unlink(tmp.c_str());
        return false;
    }
    const auto parent = path.has_parent_path() ? path.parent_path() : std::filesystem::path(".");
    if (!fsync_directory(parent, error)) return false;
    return true;
}
#endif

bool secure_regular_file_common(const std::filesystem::path& path, std::uint64_t max_bytes,
                                std::string& error) {
    std::error_code ec;
    const auto status = std::filesystem::symlink_status(path, ec);
    if (ec || !std::filesystem::is_regular_file(status)) {
        error = "package/library is not a regular file";
        return false;
    }
    const auto size = std::filesystem::file_size(path, ec);
    if (ec || size == 0 || size > max_bytes) {
        error = "file size is outside the supported bound";
        return false;
    }
#ifndef _WIN32
    struct stat st {};
    if (::lstat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) {
        error = "path is not a regular non-symlink file";
        return false;
    }
    if ((st.st_mode & (S_IWGRP | S_IWOTH)) != 0) {
        error = "file is group/world writable";
        return false;
    }
    const auto euid = ::geteuid();
    if (st.st_uid != euid && st.st_uid != 0) {
        error = "file is not owned by the current user or root";
        return false;
    }
#else
    const auto attributes = GetFileAttributesW(path.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES ||
        (attributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) != 0) {
        error = "path is not a regular non-reparse file";
        return false;
    }
#endif
    return true;
}

bool read_bounded_file(const std::filesystem::path& path, std::uint64_t max_bytes,
                       std::string& contents, std::string& error) {
#ifndef _WIN32
    // Files created by the package verifier use the strict private reader;
    // user-supplied packages are validated separately above.
    Fd fd;
    struct stat st {};
    if (!open_secure_regular(path, fd, st, error, false)) return false;
    if (static_cast<std::uint64_t>(st.st_size) > max_bytes) {
        error = "file exceeds size bound";
        return false;
    }
    contents.assign(static_cast<std::size_t>(st.st_size), '\0');
    std::size_t offset = 0;
    while (offset < contents.size()) {
        const auto n = ::read(fd.value, contents.data() + offset, contents.size() - offset);
        if (n > 0) { offset += static_cast<std::size_t>(n); continue; }
        if (n < 0 && errno == EINTR) continue;
        error = "file read failed";
        return false;
    }
    return true;
#else
    std::ifstream file(path, std::ios::binary);
    if (!file) { error = "cannot open file"; return false; }
    file.seekg(0, std::ios::end);
    const auto size = file.tellg();
    if (size < 0 || static_cast<std::uint64_t>(size) > max_bytes) {
        error = "file exceeds size bound";
        return false;
    }
    file.seekg(0);
    contents.assign(static_cast<std::size_t>(size), '\0');
    file.read(contents.data(), static_cast<std::streamsize>(contents.size()));
    if (!file && !contents.empty()) { error = "file read failed"; return false; }
    return true;
#endif
}

std::string normalize_fingerprint(std::string_view text);

struct Manifest {
    int schema_version = kInstallSchemaVersion;
    std::string architecture, driver_version, driver_stack, package_filename;
    std::string package_sha256, source_url, version_key, library_relative, library_sha256;
    std::vector<std::string> notices;
    std::string acquisition_method, package_format, package_version, package_revision;
    std::uint64_t package_bytes = 0;
    std::string repository_identity, repository_url, signing_key_fingerprint, signing_key_uid;
    std::uint64_t repository_metadata_bytes = 0;
    std::uint64_t metadata_network_bytes = 0;
    std::uint64_t total_network_bytes = 0;
    std::uint64_t application_payload_bytes = 0;
    std::uint64_t network_header_bytes = 0;
    std::uint64_t network_transport_bytes = 0;
    std::uint64_t transport_overhead_bytes = 0;
    std::uint64_t failed_attempt_bytes = 0;
    std::uint64_t cache_read_bytes = 0;
    std::uint64_t cache_write_bytes = 0;
    bool accounting_present = false;
    bool network_accounting_complete = false;
    std::uint64_t installation_duration_ms = 0;
    std::string cache_utilization, fallback_reason, installation_status;
    bool probe_present = false;
    std::string probe_state, probe_reason;
    bool hotspot_supported = false;
    bool memory_junction_supported = false;
    bool capability_mask_known = false;
    std::uint32_t capability_mask = 0;
};

std::string manifest_json(const Manifest& manifest) {
    std::unique_ptr<yyjson_mut_doc, decltype(&yyjson_mut_doc_free)> doc(
        yyjson_mut_doc_new(nullptr), yyjson_mut_doc_free);
    if (!doc) return {};
    auto* root = yyjson_mut_obj(doc.get());
    yyjson_mut_doc_set_root(doc.get(), root);
    yyjson_mut_obj_add_uint(doc.get(), root, "schema_version",
                            static_cast<std::uint64_t>(manifest.schema_version));
    yyjson_mut_obj_add_strcpy(doc.get(), root, "architecture", manifest.architecture.c_str());
    yyjson_mut_obj_add_strcpy(doc.get(), root, "driver_version", manifest.driver_version.c_str());
    yyjson_mut_obj_add_strcpy(doc.get(), root, "driver_stack", manifest.driver_stack.c_str());
    yyjson_mut_obj_add_strcpy(doc.get(), root, "package_filename", manifest.package_filename.c_str());
    yyjson_mut_obj_add_strcpy(doc.get(), root, "package_sha256", manifest.package_sha256.c_str());
    yyjson_mut_obj_add_strcpy(doc.get(), root, "source_url", manifest.source_url.c_str());
    yyjson_mut_obj_add_strcpy(doc.get(), root, "version_key", manifest.version_key.c_str());
    yyjson_mut_obj_add_strcpy(doc.get(), root, "library_relative_path", manifest.library_relative.c_str());
    yyjson_mut_obj_add_strcpy(doc.get(), root, "library_sha256", manifest.library_sha256.c_str());
    auto* notice_array = yyjson_mut_arr(doc.get());
    for (const auto& notice : manifest.notices)
        yyjson_mut_arr_add_strcpy(doc.get(), notice_array, notice.c_str());
    yyjson_mut_obj_add_val(doc.get(), root, "notices", notice_array);
    if (manifest.schema_version >= kInstallSchemaVersion) {
        yyjson_mut_obj_add_strcpy(doc.get(), root, "acquisition_method", manifest.acquisition_method.c_str());
        yyjson_mut_obj_add_strcpy(doc.get(), root, "package_format", manifest.package_format.c_str());
        yyjson_mut_obj_add_strcpy(doc.get(), root, "package_version", manifest.package_version.c_str());
        yyjson_mut_obj_add_strcpy(doc.get(), root, "package_revision", manifest.package_revision.c_str());
        yyjson_mut_obj_add_uint(doc.get(), root, "package_bytes", manifest.package_bytes);
        yyjson_mut_obj_add_strcpy(doc.get(), root, "repository_identity", manifest.repository_identity.c_str());
        yyjson_mut_obj_add_strcpy(doc.get(), root, "repository_url", manifest.repository_url.c_str());
        yyjson_mut_obj_add_strcpy(doc.get(), root, "signing_key_fingerprint",
                                  manifest.signing_key_fingerprint.c_str());
        yyjson_mut_obj_add_strcpy(doc.get(), root, "signing_key_uid", manifest.signing_key_uid.c_str());
        yyjson_mut_obj_add_uint(doc.get(), root, "repository_metadata_bytes",
                                manifest.repository_metadata_bytes);
        yyjson_mut_obj_add_uint(doc.get(), root, "metadata_network_bytes",
                                manifest.metadata_network_bytes);
        yyjson_mut_obj_add_uint(doc.get(), root, "total_network_bytes",
                                manifest.total_network_bytes);
        yyjson_mut_obj_add_uint(doc.get(), root, "application_payload_bytes",
                                manifest.application_payload_bytes);
        yyjson_mut_obj_add_uint(doc.get(), root, "network_header_bytes",
                                manifest.network_header_bytes);
        yyjson_mut_obj_add_uint(doc.get(), root, "network_transport_bytes",
                                manifest.network_transport_bytes);
        yyjson_mut_obj_add_uint(doc.get(), root, "transport_overhead_bytes",
                                manifest.transport_overhead_bytes);
        yyjson_mut_obj_add_uint(doc.get(), root, "failed_attempt_bytes",
                                manifest.failed_attempt_bytes);
        yyjson_mut_obj_add_uint(doc.get(), root, "cache_read_bytes",
                                manifest.cache_read_bytes);
        yyjson_mut_obj_add_uint(doc.get(), root, "cache_write_bytes",
                                manifest.cache_write_bytes);
        yyjson_mut_obj_add_bool(doc.get(), root, "network_accounting_complete",
                                manifest.network_accounting_complete);
        yyjson_mut_obj_add_uint(doc.get(), root, "installation_duration_ms",
                                manifest.installation_duration_ms);
        yyjson_mut_obj_add_strcpy(doc.get(), root, "cache_utilization",
                                  manifest.cache_utilization.c_str());
        yyjson_mut_obj_add_strcpy(doc.get(), root, "fallback_reason",
                                  manifest.fallback_reason.c_str());
        yyjson_mut_obj_add_strcpy(doc.get(), root, "installation_status",
                                  manifest.installation_status.c_str());
        if (manifest.probe_present) {
            auto* probe = yyjson_mut_obj(doc.get());
            yyjson_mut_obj_add_strcpy(doc.get(), probe, "state", manifest.probe_state.c_str());
            yyjson_mut_obj_add_strcpy(doc.get(), probe, "reason", manifest.probe_reason.c_str());
            yyjson_mut_obj_add_bool(doc.get(), probe, "hotspot_supported", manifest.hotspot_supported);
            yyjson_mut_obj_add_bool(doc.get(), probe, "memory_junction_supported",
                                    manifest.memory_junction_supported);
            yyjson_mut_obj_add_bool(doc.get(), probe, "capability_mask_known",
                                    manifest.capability_mask_known);
            yyjson_mut_obj_add_uint(doc.get(), probe, "capability_mask", manifest.capability_mask);
            yyjson_mut_obj_add_val(doc.get(), root, "probe", probe);
        }
    }
    const std::unique_ptr<char, decltype(&std::free)> raw(
        yyjson_mut_write(doc.get(), YYJSON_WRITE_PRETTY, nullptr), std::free);
    if (!raw) return {};
    return std::string(raw.get()) + "\n";
}

std::string get_string(yyjson_val* root, const char* key) {
    auto* value = yyjson_obj_get(root, key);
    if (!yyjson_is_str(value)) return {};
    return std::string(yyjson_get_str(value), yyjson_get_len(value));
}

bool get_uint(yyjson_val* root, const char* key, std::uint64_t& out) {
    auto* value = yyjson_obj_get(root, key);
    if (!yyjson_is_uint(value)) return false;
    out = yyjson_get_uint(value);
    return true;
}

bool angled_valid_filename(std::string_view name) {
    if (name.empty() || name.size() > kMaxPackageFilenameBytes) return false;
    if (name == "." || name == "..") return false;
    for (const char c : name) {
        const auto byte = static_cast<unsigned char>(c);
        if (byte < 32 || byte == 127 || c == '/' || c == '\\') return false;
    }
    return true;
}

bool valid_acquisition_method(std::string_view method) {
    return method == "official_nvidia_standalone_deb" || method == "offline_deb" ||
           method == "official_nvidia_run_fallback" || method == "offline_run";
}

bool parse_manifest(std::string_view text, Manifest& out, std::string& error) {
    std::unique_ptr<yyjson_doc, decltype(&yyjson_doc_free)> doc(
        yyjson_read(text.data(), text.size(), 0), yyjson_doc_free);
    if (!doc) { error = "manifest is not valid JSON"; return false; }
    auto* root = yyjson_doc_get_root(doc.get());
    if (!yyjson_is_obj(root)) { error = "manifest root is not an object"; return false; }
    auto* version = yyjson_obj_get(root, "schema_version");
    if (!yyjson_is_uint(version)) {
        error = "unsupported manifest schema_version";
        return false;
    }
    const auto schema = yyjson_get_uint(version);
    if (schema != static_cast<std::uint64_t>(kInstallSchemaVersion) &&
        schema != static_cast<std::uint64_t>(kLegacyInstallSchemaVersion)) {
        error = "unsupported manifest schema_version";
        return false;
    }
    out.schema_version = static_cast<int>(schema);
    out.architecture = get_string(root, "architecture");
    out.driver_version = get_string(root, "driver_version");
    out.driver_stack = get_string(root, "driver_stack");
    out.package_filename = get_string(root, "package_filename");
    out.package_sha256 = lower_ascii(get_string(root, "package_sha256"));
    out.source_url = get_string(root, "source_url");
    out.version_key = get_string(root, "version_key");
    out.library_relative = get_string(root, "library_relative_path");
    out.library_sha256 = lower_ascii(get_string(root, "library_sha256"));
    if (!valid_architecture(out.architecture) || !valid_driver_version(out.driver_version) ||
        out.driver_stack.empty() || !angled_valid_filename(out.package_filename) ||
        !all_hex(out.package_sha256, 64, true) || out.source_url.empty() ||
        out.source_url.size() > 1024 ||
        out.source_url.find_first_of("\r\n\0", 0, 3) != std::string::npos ||
        out.version_key != out.architecture + "/" + out.driver_version ||
        !detail::validate_relative_member_path(out.library_relative, error) ||
        !all_hex(out.library_sha256, 64, true)) {
        if (error.empty()) error = "manifest fields are invalid";
        return false;
    }
    auto* notices = yyjson_obj_get(root, "notices");
    if (!yyjson_is_arr(notices) || yyjson_arr_size(notices) == 0 || yyjson_arr_size(notices) > 8) {
        error = "manifest notices are invalid";
        return false;
    }
    out.notices.clear();
    std::size_t index = 0, max = 0;
    yyjson_val* item = nullptr;
    yyjson_arr_foreach(notices, index, max, item) {
        if (!yyjson_is_str(item)) { error = "manifest notice is not a string"; return false; }
        std::string name(yyjson_get_str(item), yyjson_get_len(item));
        if (!detail::validate_relative_member_path(name, error)) return false;
        out.notices.push_back(std::move(name));
    }
    if (out.schema_version == kLegacyInstallSchemaVersion) {
        out.acquisition_method = "legacy_v1";
        out.package_format = "unknown";
        out.cache_utilization = "unknown";
        out.installation_status = "legacy_installed";
        out.package_bytes = 0;
        out.accounting_present = false;
        out.network_accounting_complete = false;
        return true;
    }
    out.acquisition_method = get_string(root, "acquisition_method");
    out.package_format = get_string(root, "package_format");
    out.package_version = get_string(root, "package_version");
    out.package_revision = get_string(root, "package_revision");
    out.repository_identity = get_string(root, "repository_identity");
    out.repository_url = get_string(root, "repository_url");
    out.signing_key_fingerprint = get_string(root, "signing_key_fingerprint");
    out.signing_key_uid = get_string(root, "signing_key_uid");
    out.cache_utilization = get_string(root, "cache_utilization");
    out.fallback_reason = get_string(root, "fallback_reason");
    out.installation_status = get_string(root, "installation_status");
    if (!valid_acquisition_method(out.acquisition_method) ||
        out.installation_status != "installed_private" ||
        (out.package_format != "deb" && out.package_format != "run") ||
        !get_uint(root, "package_bytes", out.package_bytes) ||
        !get_uint(root, "repository_metadata_bytes", out.repository_metadata_bytes) ||
        !get_uint(root, "metadata_network_bytes", out.metadata_network_bytes) ||
        !get_uint(root, "total_network_bytes", out.total_network_bytes) ||
        !get_uint(root, "installation_duration_ms", out.installation_duration_ms) ||
        out.package_bytes == 0 || out.cache_utilization.empty() ||
        out.total_network_bytes < out.metadata_network_bytes) {
        if (error.empty()) error = "manifest provenance fields are invalid";
        return false;
    }
    auto* accounting_flag = yyjson_obj_get(root, "network_accounting_complete");
    if (accounting_flag) {
        if (!yyjson_is_bool(accounting_flag) ||
            !get_uint(root, "application_payload_bytes", out.application_payload_bytes) ||
            !get_uint(root, "network_header_bytes", out.network_header_bytes) ||
            !get_uint(root, "network_transport_bytes", out.network_transport_bytes) ||
            !get_uint(root, "transport_overhead_bytes", out.transport_overhead_bytes) ||
            !get_uint(root, "failed_attempt_bytes", out.failed_attempt_bytes) ||
            !get_uint(root, "cache_read_bytes", out.cache_read_bytes) ||
            !get_uint(root, "cache_write_bytes", out.cache_write_bytes)) {
            error = "manifest network accounting fields are invalid";
            return false;
        }
        out.network_accounting_complete = yyjson_get_bool(accounting_flag);
        out.accounting_present = true;
        if (out.application_payload_bytes > out.total_network_bytes ||
            out.network_transport_bytes != out.network_header_bytes + out.total_network_bytes ||
            out.transport_overhead_bytes != out.network_transport_bytes - out.application_payload_bytes ||
            out.failed_attempt_bytes > out.network_transport_bytes) {
            error = "manifest network accounting values are inconsistent";
            return false;
        }
    } else {
        out.accounting_present = false;
        out.network_accounting_complete = false;
    }
    const bool deb_method = out.acquisition_method == "official_nvidia_standalone_deb" ||
                            out.acquisition_method == "offline_deb";
    if ((deb_method && out.package_format != "deb") ||
        (!deb_method && out.package_format != "run")) {
        error = "manifest acquisition method and package format conflict";
        return false;
    }
    if (out.package_format == "deb") {
        if (out.package_bytes > kMaxDebPackageBytes) {
            error = "manifest Debian package identity is invalid";
            return false;
        }
        if (out.acquisition_method == "official_nvidia_standalone_deb") {
            std::string upstream, revision, version_error;
            if (!detail::parse_deb_version(out.package_version, upstream, revision, version_error) ||
                upstream != out.driver_version || revision != out.package_revision ||
                out.package_filename.rfind("libnvidia-api1_", 0) != 0) {
                error = "manifest Debian package identity is invalid";
                return false;
            }
        } else if (!out.package_version.empty()) {
            std::string upstream, revision, version_error;
            if (!detail::parse_deb_version(out.package_version, upstream, revision, version_error) ||
                upstream != out.driver_version || revision != out.package_revision) {
                error = "manifest Debian package identity is invalid";
                return false;
            }
        } else if (!out.package_revision.empty()) {
            error = "manifest Debian package revision is invalid";
            return false;
        }
    } else {
        if (out.package_bytes > kMaxPackageBytes || !out.package_version.empty() ||
            !out.package_revision.empty()) {
            error = "manifest run package identity is invalid";
            return false;
        }
    }
    if (!out.signing_key_fingerprint.empty()) {
        std::string normalized = normalize_fingerprint(out.signing_key_fingerprint);
        if (normalized.empty()) { error = "manifest signing identity is invalid"; return false; }
        out.signing_key_fingerprint = std::move(normalized);
    }
    if (out.repository_url.size() > 512 ||
        out.repository_url.find_first_of("\r\n\0", 0, 3) != std::string::npos ||
        out.repository_identity.size() > 128 ||
        out.signing_key_uid.size() > 256 ||
        out.cache_utilization.size() > 128 ||
        out.fallback_reason.size() > 512) {
        error = "manifest provenance metadata exceeds bounds";
        return false;
    }
    auto* probe = yyjson_obj_get(root, "probe");
    if (probe) {
        if (!yyjson_is_obj(probe)) { error = "manifest probe is invalid"; return false; }
        out.probe_state = get_string(probe, "state");
        out.probe_reason = get_string(probe, "reason");
        auto* hotspot = yyjson_obj_get(probe, "hotspot_supported");
        auto* memory = yyjson_obj_get(probe, "memory_junction_supported");
        auto* known = yyjson_obj_get(probe, "capability_mask_known");
        auto* mask = yyjson_obj_get(probe, "capability_mask");
        if (!yyjson_is_bool(hotspot) || !yyjson_is_bool(memory) ||
            !yyjson_is_bool(known) || !yyjson_is_uint(mask)) {
            error = "manifest probe fields are invalid";
            return false;
        }
        out.probe_present = true;
        out.hotspot_supported = yyjson_get_bool(hotspot);
        out.memory_junction_supported = yyjson_get_bool(memory);
        out.capability_mask_known = yyjson_get_bool(known);
        out.capability_mask = static_cast<std::uint32_t>(yyjson_get_uint(mask));
    }
    return true;
}

bool validate_private_subpath(const std::filesystem::path& root, const std::string& relative,
                              bool want_directory, std::filesystem::path& result,
                              std::string& error) {
    if (!detail::validate_relative_member_path(relative, error)) return false;
    std::filesystem::path current = root;
    result = root;
#ifndef _WIN32
    std::size_t start = 0;
    while (start <= relative.size()) {
        const auto slash = relative.find('/', start);
        const auto part = relative.substr(start, slash == std::string::npos ? std::string::npos : slash - start);
        current /= part;
        const bool is_leaf = slash == std::string::npos;
        struct stat st {};
        if (::lstat(current.c_str(), &st) != 0) {
            error = "private path is missing";
            return false;
        }
        if (S_ISLNK(st.st_mode)) { error = "private path contains a symlink"; return false; }
        if (is_leaf) {
            if (want_directory != S_ISDIR(st.st_mode)) {
                error = want_directory ? "private path is not a directory" : "private path is not a file";
                return false;
            }
        } else if (!S_ISDIR(st.st_mode)) {
            error = "private path component is not a directory";
            return false;
        }
        if (st.st_uid != ::geteuid() && st.st_uid != 0) {
            error = "private path is not owned by the current user";
            return false;
        }
        if ((st.st_mode & (S_IWGRP | S_IWOTH)) != 0) {
            error = "private path is group/world writable";
            return false;
        }
        if (slash == std::string::npos) break;
        start = slash + 1;
    }
#else
    result = root / std::filesystem::path(relative);
    std::error_code ec;
    if (want_directory ? !std::filesystem::is_directory(result, ec) :
                         !std::filesystem::is_regular_file(result, ec)) {
        error = "private path is invalid";
        return false;
    }
#endif
    result = current;
    return true;
}

bool verify_private_installation(const std::filesystem::path& data_directory,
                                 const std::string& expected_driver,
                                 const std::string& expected_architecture,
                                 Manifest* manifest_out,
                                 std::filesystem::path* library_out,
                                 bool& present, std::string& error) {
    present = false;
    const auto root = install_root(data_directory);
    if (root.empty()) { error = "cannot determine private data directory"; return false; }
#ifndef _WIN32
    std::error_code ec;
    const auto root_status = std::filesystem::symlink_status(root, ec);
    if (ec || !std::filesystem::exists(root_status)) { error = "not_installed"; return false; }
    if (!trusted_directory(root, true, error)) return false;
    const auto manifest_path = root / kManifestName;
    struct stat st {};
    if (::lstat(manifest_path.c_str(), &st) != 0) {
        if (errno == ENOENT) { error = "not_installed"; return false; }
        error = "cannot inspect private manifest";
        return false;
    }
    present = true;
    std::string text;
    if (!read_secure_file(manifest_path, kMaxManifestBytes, text, error)) return false;
    Manifest manifest;
    if (!parse_manifest(text, manifest, error)) return false;
    const auto arch = host_architecture();
    if (manifest.architecture != arch) {
        error = "private installation architecture does not match this host";
        return false;
    }
    if (!expected_architecture.empty() && manifest.architecture != expected_architecture) {
        error = "private installation architecture does not match the request";
        return false;
    }
    if (!expected_driver.empty() && manifest.driver_version != expected_driver) {
        error = "private installation driver version does not match the installed driver";
        return false;
    }
    std::filesystem::path license_check;
    for (const auto& notice : manifest.notices)
        if (!validate_private_subpath(root, notice, false, license_check, error)) return false;
    std::filesystem::path library_path;
    if (!validate_private_subpath(root, manifest.library_relative, false, library_path, error))
        return false;
    if (static_cast<std::uint64_t>(std::filesystem::file_size(library_path, ec)) > kMaxLibraryBytes ||
        ec) {
        error = "private library size is invalid";
        return false;
    }
    std::string hash_error;
    const auto actual = tst::crypto::file_sha256(library_path, hash_error);
    if (actual != manifest.library_sha256) {
        error = "private library integrity hash mismatch";
        return false;
    }
    if (!detail::validate_elf_library(library_path, manifest.architecture,
                                      manifest.driver_version, error)) return false;
    if (manifest_out) *manifest_out = manifest;
    if (library_out) *library_out = library_path;
    return true;
#else
    (void)expected_driver;
    (void)expected_architecture;
    (void)manifest_out;
    (void)library_out;
    error = "windows_uses_system_nvapi";
    return false;
#endif
}

#ifndef _WIN32
struct ChildGuard {
    pid_t pid = -1;
    bool active = false;
    ~ChildGuard() { stop(); }
    void stop() {
        if (!active || pid <= 0) return;
        ::kill(-pid, SIGTERM);
        ::kill(pid, SIGTERM);
        const auto deadline = Clock::now() + std::chrono::milliseconds(500);
        int status = 0;
        while (Clock::now() < deadline) {
            const auto r = ::waitpid(pid, &status, WNOHANG);
            if (r == pid) { active = false; return; }
            if (r < 0 && errno != EINTR) { active = false; return; }
            ::usleep(20000);
        }
        ::kill(-pid, SIGKILL);
        ::kill(pid, SIGKILL);
        while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
        active = false;
    }
    bool wait_exit(int& status_out, unsigned timeout_ms) {
        if (!active) return false;
        const auto deadline = Clock::now() + std::chrono::milliseconds(timeout_ms);
        for (;;) {
            const auto r = ::waitpid(pid, &status_out, WNOHANG);
            if (r == pid) { active = false; return true; }
            if (r < 0) { if (errno == EINTR) continue; active = false; return false; }
            if (Clock::now() >= deadline) return false;
            ::usleep(10000);
        }
    }
};

std::string find_zstd(const std::string& requested, std::string& error) {
    std::vector<std::string> candidates;
    if (!requested.empty()) candidates.push_back(requested);
    else candidates = {"/usr/bin/zstd", "/bin/zstd", "/usr/local/bin/zstd"};
    for (const auto& candidate : candidates) {
        if (candidate.empty() || candidate[0] != '/') continue;
        struct stat st {};
        if (::lstat(candidate.c_str(), &st) != 0) continue;
        if (S_ISLNK(st.st_mode)) {
            // Resolve system alternatives but validate the resolved target.
            char* resolved = ::realpath(candidate.c_str(), nullptr);
            if (!resolved) continue;
            const std::string target(resolved);
            std::free(resolved);
            if (::stat(target.c_str(), &st) != 0) continue;
            if (!S_ISREG(st.st_mode) || st.st_uid != 0 || (st.st_mode & (S_IWGRP | S_IWOTH)) != 0 ||
                (st.st_mode & (S_IXUSR | S_IXOTH)) == 0) continue;
            return target;
        }
        if (!S_ISREG(st.st_mode)) continue;
        const auto euid = ::geteuid();
        if (!requested.empty()) {
            if (st.st_uid != euid && st.st_uid != 0) continue;
        } else if (st.st_uid != 0 && st.st_uid != euid) {
            continue;
        }
        if ((st.st_mode & (S_IWGRP | S_IWOTH)) != 0) continue;
        if ((st.st_mode & S_IXUSR) == 0) continue;
        return candidate;
    }
    error = "zstd executable is not available from a trusted absolute path";
    return {};
}

struct Stream {
    Fd out;
    Fd err;
    std::string stderr_text;
    Clock::time_point deadline;
    std::uint64_t consumed = 0;
    std::uint64_t max_bytes = kMaxTarStreamBytes;

    bool read_exact(void* destination, std::size_t bytes, std::string& error, bool eof_ok = false) {
        auto* out_bytes = static_cast<unsigned char*>(destination);
        std::size_t filled = 0;
        while (filled < bytes) {
            if (Clock::now() >= deadline) { error = "archive extraction timed out"; return false; }
            pollfd fds[2]{};
            int count = 0;
            if (out.value >= 0) fds[count++] = {out.value, POLLIN, 0};
            if (err.value >= 0) fds[count++] = {err.value, POLLIN, 0};
            if (!count) { error = "archive stream closed"; return false; }
            const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
                deadline - Clock::now()).count();
            const int ready = ::poll(fds, static_cast<nfds_t>(count), static_cast<int>(std::max<long long>(1, std::min<long long>(remaining, 1000))));
            if (ready < 0) {
                if (errno == EINTR) continue;
                error = "poll failed while extracting archive";
                return false;
            }
            if (ready == 0) continue;
            for (int i = 0; i < count; ++i) {
                if (fds[i].revents & (POLLERR | POLLNVAL)) {
                    if (fds[i].fd == out.value) { error = "archive stream error"; return false; }
                    err.reset();
                }
                if (!(fds[i].revents & (POLLIN | POLLHUP))) continue;
                if (fds[i].fd == err.value) {
                    char scratch[4096];
                    const auto n = ::read(err.value, scratch, sizeof(scratch));
                    if (n > 0) {
                        if (stderr_text.size() < 4096)
                            stderr_text.append(scratch, std::min<std::size_t>(static_cast<std::size_t>(n), 4096 - stderr_text.size()));
                    } else if (n == 0 || (n < 0 && errno != EINTR && errno != EAGAIN)) {
                        err.reset();
                    }
                    continue;
                }
                const auto want = std::min<std::size_t>(bytes - filled, 65536);
                const auto n = ::read(out.value, out_bytes + filled, want);
                if (n > 0) {
                    filled += static_cast<std::size_t>(n);
                    consumed += static_cast<std::uint64_t>(n);
                    if (consumed > max_bytes) {
                        error = "archive stream exceeds extraction bound";
                        return false;
                    }
                } else if (n == 0) {
                    if (eof_ok && filled == 0) return true;
                    error = "archive stream ended unexpectedly";
                    return false;
                } else if (errno != EINTR && errno != EAGAIN) {
                    error = std::string("archive stream read failed: ") + std::strerror(errno);
                    return false;
                }
            }
        }
        return true;
    }

    bool drain_payload(std::uint64_t bytes, std::uint64_t& total, std::string& error) {
        std::array<unsigned char, 65536> buffer{};
        while (bytes > 0) {
            const auto chunk = static_cast<std::size_t>(std::min<std::uint64_t>(bytes, buffer.size()));
            if (!read_exact(buffer.data(), chunk, error)) return false;
            bytes -= chunk;
            total += chunk;
        }
        return true;
    }

    bool read_all(std::string& output, std::size_t max_output, std::string& error) {
        bool out_eof = out.value < 0;
        bool err_eof = err.value < 0;
        std::array<char, 65536> buffer{};
        while (!out_eof || !err_eof) {
            if (Clock::now() >= deadline) { error = "helper timed out"; return false; }
            pollfd fds[2]{};
            int count = 0;
            if (!out_eof) fds[count++] = {out.value, POLLIN, 0};
            if (!err_eof) fds[count++] = {err.value, POLLIN, 0};
            if (!count) break;
            const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
                deadline - Clock::now()).count();
            const int ready = ::poll(fds, static_cast<nfds_t>(count),
                static_cast<int>(std::max<long long>(1, std::min<long long>(remaining, 1000))));
            if (ready < 0) {
                if (errno == EINTR) continue;
                error = "poll failed while reading helper output";
                return false;
            }
            if (ready == 0) continue;
            for (int i = 0; i < count; ++i) {
                const bool is_err = !out_eof && fds[i].fd == out.value ? false :
                    (!err_eof && fds[i].fd == err.value);
                if (fds[i].revents & POLLNVAL) { error = "helper output descriptor invalid"; return false; }
                if (is_err) {
                    if (!(fds[i].revents & (POLLIN | POLLHUP | POLLERR))) continue;
                    const auto n = ::read(err.value, buffer.data(), buffer.size());
                    if (n > 0) {
                        if (stderr_text.size() < 4096)
                            stderr_text.append(buffer.data(), std::min<std::size_t>(
                                static_cast<std::size_t>(n), 4096 - stderr_text.size()));
                    } else if (n == 0 || (n < 0 && errno != EINTR && errno != EAGAIN)) {
                        err.reset();
                        err_eof = true;
                    }
                } else {
                    if (!(fds[i].revents & (POLLIN | POLLHUP | POLLERR))) continue;
                    const auto n = ::read(out.value, buffer.data(), buffer.size());
                    if (n > 0) {
                        if (output.size() + static_cast<std::size_t>(n) > max_output) {
                            error = "helper output exceeds bound";
                            return false;
                        }
                        output.append(buffer.data(), static_cast<std::size_t>(n));
                        consumed += static_cast<std::uint64_t>(n);
                        if (consumed > max_bytes) { error = "helper output exceeds bound"; return false; }
                    } else if (n == 0 || (n < 0 && errno != EINTR && errno != EAGAIN)) {
                        out.reset();
                        out_eof = true;
                    }
                }
            }
        }
        return true;
    }
};
#endif

bool parse_octal(std::string_view field, std::uint64_t& out) {
    out = 0;
    bool any = false;
    bool started = false;
    for (std::size_t i = 0; i < field.size(); ++i) {
        const char c = field[i];
        if (c == '\0') {
            if (!any && i == 0) return false;
            break;
        }
        if (c == ' ' && !started) continue;
        if (c < '0' || c > '7') return false;
        started = true;
        any = true;
        if (out > (std::numeric_limits<std::uint64_t>::max() >> 3)) return false;
        out = (out << 3) | static_cast<std::uint64_t>(c - '0');
    }
    return any;
}

bool valid_tar_checksum(const std::array<unsigned char, 512>& header) {
    std::uint64_t expected = 0;
    if (!parse_octal(std::string_view(reinterpret_cast<const char*>(header.data() + 148), 8), expected))
        return false;
    std::uint64_t sum = 0;
    for (std::size_t i = 0; i < header.size(); ++i)
        sum += (i >= 148 && i < 156) ? static_cast<unsigned char>(' ') : header[i];
    return sum == expected;
}

std::string tar_field(const std::array<unsigned char, 512>& header, std::size_t offset,
                      std::size_t length) {
    const char* data = reinterpret_cast<const char*>(header.data() + offset);
    std::size_t size = 0;
    while (size < length && data[size] != '\0') ++size;
    return std::string(data, size);
}

bool parse_tar_header(const std::array<unsigned char, 512>& header, std::string& name,
                      std::uint64_t& size, char& type, std::string& error) {
    if (!valid_tar_checksum(header)) {
        error = "tar header checksum mismatch";
        return false;
    }
    auto name_part = tar_field(header, 0, 100);
    auto prefix = tar_field(header, 345, 155);
    name = prefix.empty() ? name_part : prefix + "/" + name_part;
    if (!parse_octal(std::string_view(reinterpret_cast<const char*>(header.data() + 124), 12), size)) {
        error = "tar member size is invalid";
        return false;
    }
    type = static_cast<char>(header[156]);
    if (type == '\0') type = '0';
    return true;
}

bool parse_gnu_longname(const std::vector<unsigned char>& data, std::string& out,
                        std::string& error) {
    std::size_t size = data.size();
    while (size && data[size - 1] == '\0') --size;
    if (!size || size > 4096) { error = "GNU longname is outside bounds"; return false; }
    out.assign(reinterpret_cast<const char*>(data.data()), size);
    return true;
}

std::string upper_ascii(std::string value) {
    for (auto& ch : value)
        if (ch >= 'a' && ch <= 'f') ch = static_cast<char>(ch - ('a' - 'A'));
    return value;
}

std::string normalize_fingerprint(std::string_view text) {
    std::string out;
    for (const char c : text) {
        if (c == ' ' || c == '\t' || c == ':' || c == '-') continue;
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')))
            return {};
        out.push_back(c);
    }
    if (out.size() != 40 && out.size() != 64) return {};
    return upper_ascii(std::move(out));
}

bool parse_decimal_u64(std::string_view text, std::uint64_t& value) {
    if (text.empty() || text.size() > 20) return false;
    std::uint64_t parsed = 0;
    for (const char c : text) {
        if (c < '0' || c > '9') return false;
        const auto digit = static_cast<std::uint64_t>(c - '0');
        if (parsed > (std::numeric_limits<std::uint64_t>::max() - digit) / 10) return false;
        parsed = parsed * 10 + digit;
    }
    value = parsed;
    return true;
}

std::int64_t days_from_civil(int year, unsigned month, unsigned day) {
    year -= month <= 2 ? 1 : 0;
    const auto era = (year >= 0 ? year : year - 399) / 400;
    const auto yoe = static_cast<unsigned>(year - era * 400);
    const auto adjusted_month = month > 2 ? static_cast<unsigned>(month - 3)
                                          : static_cast<unsigned>(month + 9);
    const auto doy = (153u * adjusted_month + 2u) / 5u + day - 1u;
    const auto doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;
    return static_cast<std::int64_t>(era) * 146097 + static_cast<std::int64_t>(doe) - 719468;
}

bool parse_rfc2822_date(std::string_view text, std::int64_t& epoch, std::string& error) {
    std::string value = trim(text);
    // Tue, 15 Dec 2026 04:27:19 +0000
    const auto comma = value.find(',');
    if (comma == std::string::npos) { error = "date is not RFC 2822"; return false; }
    std::istringstream stream(value.substr(comma + 1));
    std::string day_text, month_text, time_text, zone_text;
    int year = 0;
    if (!(stream >> day_text >> month_text >> year >> time_text >> zone_text)) {
        error = "date is malformed";
        return false;
    }
    std::string extra;
    if (stream >> extra) { error = "date has trailing data"; return false; }
    std::uint64_t day = 0, hour = 0, minute = 0, second = 0;
    if (!parse_decimal_u64(day_text, day) || day < 1 || day > 31 ||
        year < 1970 || year > 9999 || time_text.size() != 8 || time_text[2] != ':' ||
        time_text[5] != ':') {
        error = "date fields are invalid";
        return false;
    }
    if (!parse_decimal_u64(std::string_view(time_text).substr(0, 2), hour) ||
        !parse_decimal_u64(std::string_view(time_text).substr(3, 2), minute) ||
        !parse_decimal_u64(std::string_view(time_text).substr(6, 2), second) ||
        hour > 23 || minute > 59 || second > 60) {
        error = "date time is invalid";
        return false;
    }
    static constexpr std::array<const char*, 12> months{{
        "Jan", "Feb", "Mar", "Apr", "May", "Jun",
        "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"}};
    unsigned month = 0;
    for (unsigned index = 0; index < months.size(); ++index) {
        if (month_text == months[index]) { month = index + 1; break; }
    }
    if (month == 0) { error = "date month is invalid"; return false; }
    std::int64_t zone_seconds = 0;
    if (zone_text == "UTC" || zone_text == "GMT") {
        zone_seconds = 0;
    } else if (zone_text.size() == 5 && (zone_text[0] == '+' || zone_text[0] == '-') &&
               zone_text[1] >= '0' && zone_text[1] <= '2' && zone_text[3] >= '0' && zone_text[3] <= '5') {
        std::uint64_t zone_hours = 0, zone_minutes = 0;
        if (!parse_decimal_u64(std::string_view(zone_text).substr(1, 2), zone_hours) ||
            !parse_decimal_u64(std::string_view(zone_text).substr(3, 2), zone_minutes) ||
            zone_hours > 23 || zone_minutes > 59) {
            error = "date timezone is invalid";
            return false;
        }
        zone_seconds = static_cast<std::int64_t>(zone_hours * 3600 + zone_minutes * 60);
        if (zone_text[0] == '-') zone_seconds = -zone_seconds;
    } else {
        error = "date timezone is invalid";
        return false;
    }
    const auto days = days_from_civil(year, month, static_cast<unsigned>(day));
    epoch = days * 86400 + static_cast<std::int64_t>(hour * 3600 + minute * 60 + second) - zone_seconds;
    return true;
}

struct ParsedHttpsUrl {
    std::string host;
    std::string path;
};

bool parse_https_url(std::string_view url, ParsedHttpsUrl& out, std::string& error) {
    constexpr std::string_view scheme = "https://";
    if (url.size() <= scheme.size() || url.substr(0, scheme.size()) != scheme) {
        error = "URL must use HTTPS";
        return false;
    }
    const auto rest = url.substr(scheme.size());
    if (rest.empty() || rest.find_first_of("\r\n\t \\") != std::string_view::npos ||
        rest.find('@') != std::string_view::npos || rest.find('#') != std::string_view::npos ||
        rest.find('?') != std::string_view::npos) {
        error = "URL contains unsupported characters";
        return false;
    }
    const auto slash = rest.find('/');
    if (slash == std::string_view::npos || slash == 0) {
        error = "URL has no path";
        return false;
    }
    const auto host = rest.substr(0, slash);
    if (host.find(':') != std::string_view::npos || host.empty() || host.size() > 253) {
        error = "URL host or port is not allowed";
        return false;
    }
    for (const char c : host) {
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '.' || c == '-')) {
            error = "URL host contains invalid characters";
            return false;
        }
    }
    const auto path = rest.substr(slash);
    if (path.empty() || path[0] != '/' || path.find("..") != std::string_view::npos) {
        error = "URL path is invalid";
        return false;
    }
    out.host = lower_ascii(std::string(host));
    out.path = std::string(path);
    return true;
}

bool official_url_allowed(std::string_view url, ParsedHttpsUrl& parsed, std::string& error) {
    if (!parse_https_url(url, parsed, error)) return false;
    if (parsed.host == "developer.download.nvidia.com" &&
        parsed.path.rfind("/compute/cuda/repos/", 0) == 0) return true;
    if (parsed.host == "download.nvidia.com" &&
        parsed.path.rfind("/XFree86/", 0) == 0) return true;
    error = "URL is not an official NVIDIA distribution endpoint";
    return false;
}

#ifndef _WIN32
bool validate_tool_ancestors(const std::string& path, bool strict_root,
                             std::string& error) {
    std::vector<std::string> parts;
    std::size_t start = 0;
    while (start <= path.size()) {
        const auto slash = path.find('/', start);
        const auto part = path.substr(start, slash == std::string::npos ? std::string::npos : slash - start);
        if (!part.empty()) parts.push_back(part);
        if (slash == std::string::npos) break;
        start = slash + 1;
    }
    if (parts.size() < 2) {
        error = "tool path has no trusted parent directory";
        return false;
    }
    std::string current;
    const auto euid = ::geteuid();
    for (std::size_t i = 0; i + 1 < parts.size(); ++i) {
        current += "/" + parts[i];
        struct stat st {};
        if (::lstat(current.c_str(), &st) != 0 || !S_ISDIR(st.st_mode) || S_ISLNK(st.st_mode)) {
            error = "tool path has an untrusted directory component";
            return false;
        }
        if (strict_root) {
            if (st.st_uid != 0 || (st.st_mode & (S_IWGRP | S_IWOTH)) != 0) {
                error = "system tool directory is not root-owned and non-writable";
                return false;
            }
        } else {
            if (st.st_uid != euid && st.st_uid != 0) {
                error = "tool directory is not owned by the current user or root";
                return false;
            }
            if ((st.st_mode & (S_IWGRP | S_IWOTH)) != 0 &&
                !(st.st_uid == 0 && (st.st_mode & S_ISVTX))) {
                error = "tool directory is group/world writable";
                return false;
            }
        }
    }
    return true;
}

std::string find_trusted_tool(const std::string& requested,
                              const std::vector<const char*>& defaults,
                              const char* label, std::string& error) {
    std::vector<std::string> candidates;
    if (!requested.empty()) candidates.push_back(requested);
    else for (const char* candidate : defaults) candidates.emplace_back(candidate);
    std::string detail;
    for (const auto& candidate : candidates) {
        if (candidate.empty() || candidate[0] != '/') continue;
        struct stat st {};
        if (::lstat(candidate.c_str(), &st) != 0) continue;
        std::string path = candidate;
        if (S_ISLNK(st.st_mode)) {
            char* resolved = ::realpath(candidate.c_str(), nullptr);
            if (!resolved) continue;
            path.assign(resolved);
            std::free(resolved);
            if (::stat(path.c_str(), &st) != 0) continue;
        }
        if (!S_ISREG(st.st_mode)) continue;
        const auto euid = ::geteuid();
        if (requested.empty()) {
            if (st.st_uid != 0) continue;
        } else if (st.st_uid != euid && st.st_uid != 0) {
            continue;
        }
        if ((st.st_mode & (S_IWGRP | S_IWOTH)) != 0) continue;
        if ((st.st_mode & S_IXUSR) == 0) continue;
        std::string ancestor_error;
        if (!validate_tool_ancestors(path, requested.empty(), ancestor_error)) {
            detail = ancestor_error;
            continue;
        }
        return path;
    }
    error = std::string(label) + " executable is not available from a trusted absolute path" +
        (detail.empty() ? std::string{} : " (" + detail + ")");
    return {};
}

bool run_capture(const std::string& executable, const std::vector<std::string>& args,
                 const std::optional<std::filesystem::path>& stdin_path,
                 const std::vector<std::string>& environment,
                 std::string& stdout_text, std::string& stderr_text,
                 std::size_t max_stdout, unsigned timeout_ms, int& exit_code,
                 std::string& error) {
    int out_pipe[2]{-1, -1}, err_pipe[2]{-1, -1};
    if (::pipe(out_pipe) != 0 || ::pipe(err_pipe) != 0) {
        error = "cannot create helper pipes";
        if (out_pipe[0] >= 0) { ::close(out_pipe[0]); ::close(out_pipe[1]); }
        if (err_pipe[0] >= 0) { ::close(err_pipe[0]); ::close(err_pipe[1]); }
        return false;
    }
    std::vector<std::string> argv_text;
    argv_text.reserve(args.size() + 1);
    argv_text.push_back(executable);
    for (const auto& arg : args) argv_text.push_back(arg);
    std::vector<std::vector<char>> argv_storage;
    argv_storage.reserve(argv_text.size());
    for (const auto& arg : argv_text) {
        std::vector<char> bytes(arg.begin(), arg.end());
        bytes.push_back('\0');
        argv_storage.push_back(std::move(bytes));
    }
    std::vector<char*> argv;
    argv.reserve(argv_storage.size() + 1);
    for (auto& arg : argv_storage) argv.push_back(arg.data());
    argv.push_back(nullptr);
    std::vector<std::vector<char>> env_storage;
    env_storage.reserve(environment.size());
    for (const auto& item : environment) {
        std::vector<char> bytes(item.begin(), item.end());
        bytes.push_back('\0');
        env_storage.push_back(std::move(bytes));
    }
    std::vector<char*> envp;
    envp.reserve(env_storage.size() + 1);
    for (auto& item : env_storage) envp.push_back(item.data());
    envp.push_back(nullptr);

    const pid_t child = ::fork();
    if (child < 0) {
        error = "cannot start helper process";
        ::close(out_pipe[0]); ::close(out_pipe[1]);
        ::close(err_pipe[0]); ::close(err_pipe[1]);
        return false;
    }
    if (child == 0) {
        ::setpgid(0, 0);
        if (stdin_path) {
            const int input = ::open(stdin_path->c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
            if (input < 0) ::_exit(126);
            if (::dup2(input, STDIN_FILENO) < 0) ::_exit(126);
            ::close(input);
        } else {
            const int null = ::open("/dev/null", O_RDONLY | O_CLOEXEC);
            if (null >= 0) { (void)::dup2(null, STDIN_FILENO); ::close(null); }
        }
        if (::dup2(out_pipe[1], STDOUT_FILENO) < 0 ||
            ::dup2(err_pipe[1], STDERR_FILENO) < 0) ::_exit(126);
        ::close(out_pipe[0]); ::close(out_pipe[1]);
        ::close(err_pipe[0]); ::close(err_pipe[1]);
        ::execve(executable.c_str(), argv.data(), envp.data());
        ::_exit(127);
    }
    ::setpgid(child, child);
    ::close(out_pipe[1]);
    ::close(err_pipe[1]);
    ChildGuard guard;
    guard.pid = child;
    guard.active = true;
    Stream stream;
    stream.out.reset(out_pipe[0]);
    stream.err.reset(err_pipe[0]);
    stream.deadline = Clock::now() + std::chrono::milliseconds(timeout_ms);
    if (timeout_ms == 0) stream.deadline = Clock::now() + std::chrono::seconds(kExtractionTimeoutSeconds);
    const auto read_error_before = error;
    if (!stream.read_all(stdout_text, max_stdout, error)) {
        guard.stop();
        if (error == read_error_before) error = "helper output read failed";
        return false;
    }
    int status = 0;
    if (!guard.wait_exit(status, 1000)) {
        guard.stop();
        error = "helper did not exit";
        return false;
    }
    stderr_text = stream.stderr_text;
    if (WIFEXITED(status)) exit_code = WEXITSTATUS(status);
    else if (WIFSIGNALED(status)) exit_code = 128 + WTERMSIG(status);
    else exit_code = -1;
    return true;
}

// Only the HTTPS destination proxy is admitted to the isolated curl environment.
// Support HTTP CONNECT and TLS-to-proxy URLs, including optional URL-encoded
// credentials. Reject other URL components and ambiguous authority syntax.
bool proxy_host_valid(std::string_view host) {
    if (host.empty() || host.size() > 253) return false;
    if (host.back() == '.') host.remove_suffix(1);
    while (!host.empty()) {
        const auto dot = host.find('.');
        const auto label = host.substr(0, dot);
        if (label.empty() || label.size() > 63 || label.front() == '-' ||
            label.back() == '-' ||
            label.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-") !=
                std::string_view::npos) return false;
        if (dot == std::string_view::npos) return true;
        host.remove_prefix(dot + 1);
    }
    return false;
}

bool proxy_userinfo_valid(std::string_view userinfo) {
    if (userinfo.empty() || userinfo.front() == ':') return false;
    for (std::size_t i = 0; i < userinfo.size(); ++i) {
        const char ch = userinfo[i];
        if (ch == '%') {
            if (!all_hex(userinfo.substr(i + 1, 2), 2)) return false;
            const auto byte = std::stoi(std::string(userinfo.substr(i + 1, 2)), nullptr, 16);
            if (byte < 32 || byte == 127) return false;
            i += 2;
        } else if (std::string_view("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789"
                                    "-._~!$&'()*+,;=:").find(ch) == std::string_view::npos) {
            return false;
        }
    }
    return true;
}

bool validated_https_proxy(std::string& proxy) {
    const char* value = std::getenv("https_proxy");
    if (!value || !*value) value = std::getenv("HTTPS_PROXY");
    if (!value || !*value) return true;
    constexpr std::size_t max_proxy_size = 2048;
    const std::string_view url(value, ::strnlen(value, max_proxy_size + 1));
    if (url.size() > max_proxy_size) return false;
    std::string_view authority;
    if (url.rfind("http://", 0) == 0) authority = url.substr(7);
    else if (url.rfind("https://", 0) == 0) authority = url.substr(8);
    else return false;
    if (!authority.empty() && authority.back() == '/') authority.remove_suffix(1);
    if (authority.empty() || authority.find_first_of("/?#\\") != std::string_view::npos)
        return false;
    const auto at = authority.find('@');
    if (at != std::string_view::npos) {
        if (!proxy_userinfo_valid(authority.substr(0, at))) return false;
        authority.remove_prefix(at + 1);
    }
    std::string_view port;
    if (!authority.empty() && authority.front() == '[') {
        const auto close = authority.find(']');
        if (close == std::string_view::npos) return false;
        const std::string ip(authority.substr(1, close - 1));
        in6_addr address{};
        if (::inet_pton(AF_INET6, ip.c_str(), &address) != 1) return false;
        authority.remove_prefix(close + 1);
        if (!authority.empty()) {
            if (authority.front() != ':') return false;
            port = authority.substr(1);
            if (port.empty()) return false;
        }
    } else {
        const auto colon = authority.find(':');
        if (!proxy_host_valid(authority.substr(0, colon))) return false;
        if (colon != std::string_view::npos) {
            port = authority.substr(colon + 1);
            if (port.empty()) return false;
        }
    }
    std::uint64_t port_number = 0;
    if (!port.empty() && (port.size() > 5 || !parse_decimal_u64(port, port_number) ||
                         port_number == 0 || port_number > 65535)) return false;
    proxy.assign(url);
    return true;
}

struct CurlTransferResult {
    bool attempted = false;
    bool complete = false;
    bool limit_exceeded = false;
    bool header_limit_exceeded = false;
    bool timed_out = false;
    int exit_code = -1;
    std::uint64_t body_bytes = 0;
    std::uint64_t header_bytes = 0;
    std::string headers;
    std::string error;
};

bool run_bounded_curl_transfer(const std::string& curl, const FetchRequest& request,
                               unsigned timeout_seconds, const std::string& proxy,
                               CurlTransferResult& out) {
    const std::uint64_t max_body = request.head ? 0 : request.max_bytes;
    const std::uint64_t max_header = request.max_header_bytes ? request.max_header_bytes
                                                              : kMaxHttpHeaderBytes;
    int body_pipe[2]{-1, -1}, header_pipe[2]{-1, -1}, err_pipe[2]{-1, -1};
    auto close_fd = [](int& fd) { if (fd >= 0) { ::close(fd); fd = -1; } };
    auto cleanup_pipes = [&]() {
        close_fd(body_pipe[0]); close_fd(body_pipe[1]);
        close_fd(header_pipe[0]); close_fd(header_pipe[1]);
        close_fd(err_pipe[0]); close_fd(err_pipe[1]);
    };
    if (::pipe(body_pipe) != 0 || ::pipe(header_pipe) != 0 || ::pipe(err_pipe) != 0) {
        out.error = "cannot create transfer pipes";
        cleanup_pipes();
        return false;
    }
    int output_fd = -1;
    if (!request.head) {
        output_fd = ::open(request.output.c_str(),
                           O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
        if (output_fd < 0) {
            out.error = std::string("cannot create download staging file: ") + std::strerror(errno);
            cleanup_pipes();
            return false;
        }
    }
    auto cleanup_output = [&]() {
        if (output_fd >= 0) { ::close(output_fd); output_fd = -1; }
        if (!request.head) {
            if (::unlink(request.output.c_str()) != 0 && errno != ENOENT) {
                out.error = "cannot remove incomplete download";
            }
        }
    };
    std::vector<std::string> args = {
        "--disable",
        "--fail",
        "--silent",
        "--show-error",
        "--max-redirs", "0",
        "--proto", "=https",
        "--proto-redir", "=https",
        "--tlsv1.2",
        "--connect-timeout", "15",
        "--max-time", std::to_string(timeout_seconds),
        "--dump-header", "/proc/self/fd/" + std::to_string(header_pipe[1])};
    if (request.head) {
        args.insert(args.end(), {"--head", "--output", "/dev/null"});
    } else {
        // Hard body containment is enforced by the parent-side bounded pipe
        // reader, independent of curl version, Content-Length or chunking.
        args.insert(args.end(), {"--output", "/proc/self/fd/" + std::to_string(body_pipe[1])});
    }
    args.push_back(request.url);

    std::vector<std::string> argv_text;
    argv_text.reserve(args.size() + 1);
    argv_text.push_back(curl);
    for (const auto& arg : args) argv_text.push_back(arg);
    std::vector<std::vector<char>> argv_storage;
    argv_storage.reserve(argv_text.size());
    for (const auto& arg : argv_text) {
        std::vector<char> bytes(arg.begin(), arg.end());
        bytes.push_back('\0');
        argv_storage.push_back(std::move(bytes));
    }
    std::vector<char*> argv;
    argv.reserve(argv_storage.size() + 1);
    for (auto& arg : argv_storage) argv.push_back(arg.data());
    argv.push_back(nullptr);
    std::vector<std::vector<char>> env_storage = {
        std::vector<char>{'P', 'A', 'T', 'H', '=', '/', 'u', 's', 'r', '/', 'b', 'i', 'n', ':', '/', 'b', 'i', 'n', '\0'},
        std::vector<char>{'L', 'C', '_', 'A', 'L', 'L', '=', 'C', '\0'}};
    if (!proxy.empty()) {
        // Keep proxy credentials out of argv and every user-visible message.
        const std::string entry = "https_proxy=" + proxy;
        env_storage.emplace_back(entry.begin(), entry.end());
        env_storage.back().push_back('\0');
    }
    std::vector<char*> envp;
    for (auto& item : env_storage) envp.push_back(item.data());
    envp.push_back(nullptr);

    const pid_t child = ::fork();
    if (child < 0) {
        out.error = "cannot start download helper";
        cleanup_output();
        cleanup_pipes();
        return false;
    }
    if (child == 0) {
        ::setpgid(0, 0);
        const int null_in = ::open("/dev/null", O_RDONLY | O_CLOEXEC);
        const int null_out = ::open("/dev/null", O_WRONLY | O_CLOEXEC);
        if (null_in < 0 || null_out < 0) ::_exit(126);
        if (::dup2(null_in, STDIN_FILENO) < 0 ||
            ::dup2(null_out, STDOUT_FILENO) < 0 ||
            ::dup2(err_pipe[1], STDERR_FILENO) < 0) ::_exit(126);
        ::close(null_in);
        ::close(null_out);
        ::close(body_pipe[0]);
        ::close(header_pipe[0]);
        ::close(err_pipe[0]);
        ::close(err_pipe[1]);
        if (output_fd >= 0) ::close(output_fd);
        // body_pipe[1] and header_pipe[1] remain open for /proc/self/fd/N.
        ::execve(curl.c_str(), argv.data(), envp.data());
        ::_exit(127);
    }
    ::setpgid(child, child);
    ::close(body_pipe[1]); body_pipe[1] = -1;
    ::close(header_pipe[1]); header_pipe[1] = -1;
    ::close(err_pipe[1]); err_pipe[1] = -1;
    ChildGuard guard;
    guard.pid = child;
    guard.active = true;

    const auto timeout_ms = static_cast<std::uint64_t>(timeout_seconds) * 1000ULL + 1000ULL;
    const auto deadline = Clock::now() + std::chrono::milliseconds(
        static_cast<long long>(std::min<std::uint64_t>(timeout_ms, 24ULL * 60ULL * 60ULL * 1000ULL)));
    bool body_eof = false, header_eof = false, err_eof = false;
    bool failed = false;
    std::array<char, 65536> buffer{};
    auto fail_and_stop = [&](const char* message) {
        if (out.error.empty()) out.error = message;
        failed = true;
    };
    while (!(body_eof && header_eof && err_eof)) {
        if (Clock::now() >= deadline) {
            out.timed_out = true;
            fail_and_stop("download timed out");
            break;
        }
        pollfd fds[3]{};
        int count = 0;
        auto add_fd = [&](int fd) {
            if (fd >= 0) fds[count++] = {fd, POLLIN, 0};
        };
        add_fd(body_pipe[0]);
        add_fd(header_pipe[0]);
        add_fd(err_pipe[0]);
        if (!count) break;
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
            deadline - Clock::now()).count();
        const int ready = ::poll(fds, static_cast<nfds_t>(count),
            static_cast<int>(std::max<long long>(1, std::min<long long>(remaining, 1000))));
        if (ready < 0) {
            if (errno == EINTR) continue;
            fail_and_stop("poll failed during download");
            break;
        }
        if (ready == 0) continue;
        for (int i = 0; i < count && !failed; ++i) {
            const int fd = fds[i].fd;
            if (!(fds[i].revents & (POLLIN | POLLHUP | POLLERR))) continue;
            const auto n = ::read(fd, buffer.data(), buffer.size());
            if (n < 0) {
                if (errno == EINTR) continue;
                if (errno == EAGAIN) continue;
                fail_and_stop("download read failed");
                break;
            }
            if (n == 0) {
                if (fd == body_pipe[0]) { body_eof = true; close_fd(body_pipe[0]); }
                else if (fd == header_pipe[0]) { header_eof = true; close_fd(header_pipe[0]); }
                else if (fd == err_pipe[0]) { err_eof = true; close_fd(err_pipe[0]); }
                continue;
            }
            const auto amount = static_cast<std::size_t>(n);
            if (fd == body_pipe[0]) {
                out.body_bytes += static_cast<std::uint64_t>(amount);
                if (out.body_bytes > max_body) {
                    out.limit_exceeded = true;
                    fail_and_stop("response body exceeded the configured byte limit");
                    break;
                }
                if (!request.head) {
                    std::size_t written = 0;
                    while (written < amount) {
                        const auto result = ::write(output_fd, buffer.data() + written, amount - written);
                        if (result > 0) { written += static_cast<std::size_t>(result); continue; }
                        if (result < 0 && errno == EINTR) continue;
                        fail_and_stop("cannot write download staging file");
                        break;
                    }
                }
            } else if (fd == header_pipe[0]) {
                out.header_bytes += static_cast<std::uint64_t>(amount);
                if (out.headers.size() + amount > max_header) {
                    out.header_limit_exceeded = true;
                    fail_and_stop("response headers exceeded the configured byte limit");
                    break;
                }
                out.headers.append(buffer.data(), amount);
            }
            // Drain but discard curl stderr. It can contain proxy credentials
            // or untrusted server text; diagnostics use numeric exit/status codes.
        }
        if (failed) break;
    }
    if (failed) {
        close_fd(body_pipe[0]); close_fd(header_pipe[0]); close_fd(err_pipe[0]);
        guard.stop();
        cleanup_output();
        out.attempted = true;
        out.complete = false;
        return false;
    }
    int status = 0;
    if (!guard.wait_exit(status, 1000)) {
        guard.stop();
        cleanup_output();
        out.error = "download helper did not exit";
        out.attempted = true;
        out.complete = false;
        return false;
    }
    close_fd(body_pipe[0]); close_fd(header_pipe[0]); close_fd(err_pipe[0]);
    if (output_fd >= 0) {
        if (::fsync(output_fd) != 0) {
            fail_and_stop("cannot sync download staging file");
        }
        if (::fchmod(output_fd, 0600) != 0 && out.error.empty())
            fail_and_stop("cannot secure download staging file");
        ::close(output_fd);
        output_fd = -1;
    }
    if (failed) {
        cleanup_output();
        out.attempted = true;
        out.complete = false;
        return false;
    }
    if (WIFEXITED(status)) out.exit_code = WEXITSTATUS(status);
    else if (WIFSIGNALED(status)) out.exit_code = 128 + WTERMSIG(status);
    else out.exit_code = -1;
    out.attempted = true;
    out.complete = true;
    return true;
}

void record_fetch_accounting(NetworkAccounting& accounting, FetchKind kind,
                             const FetchResponse& response, bool success) {
    if (!response.request_attempted) return;
    accounting.requests += 1;
    accounting.body_bytes += response.body_bytes_received;
    accounting.header_bytes += response.header_bytes_received;
    switch (kind) {
    case FetchKind::metadata:
        accounting.metadata_body_bytes += response.body_bytes_received;
        break;
    case FetchKind::package:
        accounting.package_body_bytes += response.body_bytes_received;
        break;
    case FetchKind::checksum:
    case FetchKind::size_probe:
        accounting.checksum_probe_body_bytes += response.body_bytes_received;
        break;
    }
    if (!response.accounting_complete) accounting.complete = false;
    if (!success)
        accounting.failed_attempt_bytes += response.body_bytes_received + response.header_bytes_received;
}

void mark_response_failed_accounting(NetworkAccounting& accounting,
                                     const FetchResponse& response) {
    accounting.failed_attempt_bytes += response.body_bytes_received + response.header_bytes_received;
}

bool parse_http_headers(const std::string& headers, int& status_code, bool& have_status,
                        std::uint64_t& content_length, bool& have_length,
                        std::string& error) {
    status_code = 0;
    have_status = false;
    content_length = 0;
    have_length = false;
    std::size_t start = 0;
    bool at_block_start = true;
    while (start <= headers.size()) {
        const auto newline = headers.find('\n', start);
        auto line = headers.substr(start, newline == std::string::npos ? std::string::npos : newline - start);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.rfind("HTTP/", 0) == 0) {
            std::istringstream stream(line);
            std::string version, code_text;
            if (!at_block_start || !(stream >> version >> code_text) || code_text.size() != 3 ||
                code_text.find_first_not_of("0123456789") != std::string::npos) {
                error = "download response status line is malformed";
                return false;
            }
            status_code = std::stoi(code_text);
            have_status = true;
            // CONNECT and interim responses have their own framing; only
            // the final origin response's Content-Length governs the body.
            content_length = 0;
            have_length = false;
        } else {
            const auto colon = line.find(':');
            if (colon != std::string::npos &&
                lower_ascii(line.substr(0, colon)) == "content-length") {
                const auto value = trim(line.substr(colon + 1));
                std::uint64_t parsed = 0;
                if (!parse_decimal_u64(value, parsed)) {
                    error = "download response has a malformed Content-Length";
                    return false;
                }
                if (have_length && parsed != content_length) {
                    error = "download response has conflicting Content-Length headers";
                    return false;
                }
                content_length = parsed;
                have_length = true;
            }
        }
        at_block_start = line.empty();
        if (newline == std::string::npos) break;
        start = newline + 1;
    }
    if (!have_status) {
        error = "download response has no HTTP status line";
        return false;
    }
    return true;
}

bool fetch_url(const ResolverOptions& options, const FetchRequest& request,
               FetchResponse& response, std::string& reason, std::string& detail) {
    response = {};
    ParsedHttpsUrl requested;
    std::string url_error;
    if (!official_url_allowed(request.url, requested, url_error)) {
        reason = "download_url_invalid";
        detail = url_error;
        return false;
    }
    if (!request.head && request.max_bytes == 0) {
        reason = "download_limit_invalid";
        detail = "download byte limit is required";
        return false;
    }
    auto validate_effective = [&](const std::string& effective) -> bool {
        ParsedHttpsUrl parsed;
        std::string parse_error;
        if (!official_url_allowed(effective, parsed, parse_error)) {
            reason = "download_redirect_rejected";
            detail = parse_error;
            return false;
        }
        if (parsed.host != requested.host || parsed.path != requested.path) {
            reason = "download_redirect_rejected";
            detail = "redirect left the exact official endpoint";
            return false;
        }
        response.effective_url = effective;
        return true;
    };
    if (options.fetch_override) {
        if (!options.fetch_override(request, response, detail)) {
            reason = "download_failed";
            if (detail.empty()) detail = "fixture download failed";
            return false;
        }
        if (!validate_effective(response.effective_url.empty() ? request.url : response.effective_url))
            return false;
        if (!request.head) {
            std::error_code ec;
            const auto status = std::filesystem::symlink_status(request.output, ec);
            if (ec || !std::filesystem::is_regular_file(status)) {
                reason = "download_failed";
                detail = "downloaded file is unavailable";
                return false;
            }
            const auto file_size = std::filesystem::file_size(request.output, ec);
            if (ec || file_size == 0 ||
                (request.max_bytes > 0 && file_size > request.max_bytes)) {
                reason = "download_failed";
                detail = "download was truncated or exceeded its bound";
                return false;
            }
            (void)::chmod(request.output.c_str(), 0600);
            if (response.content_length == 0) response.content_length = file_size;
            if (response.body_bytes_received == 0) response.body_bytes_received = file_size;
        }
        return true;
    }
    std::string tool_error;
    const auto curl = find_trusted_tool(options.curl_executable,
        {"/usr/bin/curl", "/bin/curl", "/usr/local/bin/curl"}, "curl", tool_error);
    if (curl.empty()) {
        reason = "download_helper_unavailable";
        detail = tool_error;
        return false;
    }
    std::string proxy;
    if (!validated_https_proxy(proxy)) {
        reason = "download_proxy_invalid";
        detail = "Invalid HTTPS proxy configuration. Set https_proxy or HTTPS_PROXY to an http:// or https:// proxy URL with a host, optional port and URL-encoded credentials; restart setup.";
        return false;
    }
    const unsigned timeout_seconds = request.timeout_seconds ? request.timeout_seconds : 60;
    FetchRequest bounded = request;
    if (bounded.max_header_bytes == 0) bounded.max_header_bytes = options.max_http_header_bytes;
    CurlTransferResult transfer;
    const bool ran = run_bounded_curl_transfer(curl, bounded, timeout_seconds, proxy, transfer);
    response.request_attempted = transfer.attempted;
    response.accounting_complete = transfer.complete;
    response.body_bytes_received = transfer.body_bytes;
    response.header_bytes_received = transfer.header_bytes;
    if (transfer.limit_exceeded) {
        reason = "download_limit_exceeded";
        detail = "response body exceeded the configured byte limit";
        return false;
    }
    if (transfer.header_limit_exceeded) {
        reason = "download_headers_exceeded";
        detail = "response headers exceeded the configured byte limit";
        return false;
    }
    if (transfer.timed_out) {
        reason = "download_timeout";
        detail = "Download timed out. Check network connectivity and proxy availability.";
        return false;
    }
    if (!ran) {
        reason = "download_failed";
        detail = transfer.error.empty() ? "download helper failed" : transfer.error;
        return false;
    }
    auto remove_output = [&]() {
        if (!request.head) {
            if (::unlink(request.output.c_str()) != 0 && errno != ENOENT) detail = "cannot remove incomplete download";
        }
    };
    if (transfer.exit_code != 0) {
        if (transfer.exit_code == 28 || transfer.exit_code >= 128)
            response.accounting_complete = false;
        // A CONNECT rejection can surface as curl exit 56 instead of 22.
        int status = 0;
        bool have_status = false, have_length = false;
        std::uint64_t length = 0;
        std::string header_error;
        (void)parse_http_headers(transfer.headers, status, have_status, length, have_length, header_error);
        if (!proxy.empty() && status == 407) {
            reason = "download_proxy_authentication_failed";
            detail = "HTTPS proxy rejected authentication (HTTP 407). Check the configured proxy credentials and access policy.";
        } else {
            switch (transfer.exit_code) {
            case 5:
                reason = "download_proxy_dns_failed";
                detail = "Cannot resolve the HTTPS proxy hostname. Check proxy configuration and DNS.";
                break;
            case 6:
                reason = "download_dns_failed";
                detail = "Cannot resolve the NVIDIA download hostname. Check DNS or configure https_proxy or HTTPS_PROXY before restarting setup.";
                break;
            case 7:
                reason = proxy.empty() ? "download_connection_failed" : "download_proxy_connection_failed";
                detail = proxy.empty() ? "Cannot connect to NVIDIA. Check network connectivity or the required HTTPS proxy."
                                       : "Cannot connect to the HTTPS proxy. Check its host, port and network access.";
                break;
            case 28:
                reason = "download_timeout";
                detail = "Download timed out. Check network connectivity and proxy availability.";
                break;
            case 35: case 51: case 58: case 59: case 60: case 77: case 83: case 90: case 91:
                reason = "download_tls_failed";
                detail = "TLS verification or negotiation failed. Check the system clock, trusted CA certificates and HTTPS proxy policy.";
                break;
            case 67:
                if (!proxy.empty()) {
                    reason = "download_proxy_authentication_failed";
                    detail = "HTTPS proxy negotiation or authentication failed. Check the configured proxy credentials and access policy.";
                    break;
                }
                [[fallthrough]];
            case 56: case 97:
                if (!proxy.empty()) {
                    reason = "download_proxy_connection_failed";
                    detail = "HTTPS proxy tunnel or download connection failed. Check proxy reachability and access to NVIDIA HTTPS endpoints.";
                    break;
                }
                [[fallthrough]];
            default:
                reason = "download_failed";
                detail = "download helper failed (curl exit " + std::to_string(transfer.exit_code) + ")";
                break;
            }
        }
        remove_output();
        return false;
    }
    int status_code = 0;
    bool have_status = false;
    std::uint64_t content_length = 0;
    bool have_length = false;
    std::string header_error;
    if (!parse_http_headers(transfer.headers, status_code, have_status, content_length,
                            have_length, header_error)) {
        reason = "download_failed";
        detail = header_error;
        remove_output();
        return false;
    }
    if (status_code >= 300 && status_code < 400) {
        reason = "download_redirect_rejected";
        detail = "HTTP redirects are not followed; official endpoint must return 200 directly";
        remove_output();
        return false;
    }
    if (!proxy.empty() && status_code == 407) {
        reason = "download_proxy_authentication_failed";
        detail = "HTTPS proxy rejected authentication (HTTP 407). Check the configured proxy credentials and access policy.";
        remove_output();
        return false;
    }
    if (status_code != 200) {
        reason = "download_failed";
        detail = "unexpected HTTP status " + std::to_string(status_code);
        remove_output();
        return false;
    }
    if (!validate_effective(request.url)) {
        remove_output();
        return false;
    }
    if (request.head) {
        response.content_length = content_length;
        return true;
    }
    if (have_length && transfer.body_bytes != content_length) {
        reason = "download_content_length_mismatch";
        detail = "response body length does not match Content-Length";
        remove_output();
        return false;
    }
    response.content_length = transfer.body_bytes;
    return true;
}

bool decompress_file_to_string(const std::string& executable,
                               const std::vector<std::string>& args,
                               const std::filesystem::path& input,
                               std::size_t max_output, unsigned timeout_ms,
                               std::string& output, std::string& error) {
    std::string stderr_text;
    int exit_code = -1;
    if (!run_capture(executable, args, input, {"PATH=/usr/bin:/bin", "LC_ALL=C"},
                     output, stderr_text, max_output, timeout_ms, exit_code, error))
        return false;
    if (exit_code != 0) {
        error = "decompression helper failed (exit " + std::to_string(exit_code) + ")";
        return false;
    }
    return true;
}

std::filesystem::path cache_home_path() {
    std::string base;
    if (const char* xdg = std::getenv("XDG_CACHE_HOME"); xdg && xdg[0] == '/') base = xdg;
    if (base.empty()) {
        if (const char* home = std::getenv("HOME"); home && home[0] == '/')
            base = std::string(home) + "/.cache";
    }
    if (base.empty()) return {};
    return tst::naming::application_directory(std::filesystem::path(base)) / "aurel";
}

bool read_user_file(const std::filesystem::path& path, std::uint64_t max_bytes,
                    std::string& contents, std::string& error) {
    if (path.empty()) { error = "path is empty"; return false; }
    const auto parent = path.parent_path();
    if (parent.empty() || !validate_ancestors(parent, false, error)) return false;
    if (!trusted_directory(parent, true, error)) return false;
    return read_secure_file(path, max_bytes, contents, error);
}

bool write_private_file(const std::filesystem::path& path, std::string_view data,
                        std::string& error) {
    if (!ensure_private_directory(path.parent_path(), error)) return false;
    return write_atomic_file(path, data, 0600, error);
}
#endif

} // namespace

void merge_network_accounting(NetworkAccounting& target, const NetworkAccounting& source) {
    target.complete = target.complete && source.complete;
    target.requests += source.requests;
    target.body_bytes += source.body_bytes;
    target.header_bytes += source.header_bytes;
    target.failed_attempt_bytes += source.failed_attempt_bytes;
    target.application_payload_bytes += source.application_payload_bytes;
    target.metadata_body_bytes += source.metadata_body_bytes;
    target.package_body_bytes += source.package_body_bytes;
    target.checksum_probe_body_bytes += source.checksum_probe_body_bytes;
    target.cache_read_bytes += source.cache_read_bytes;
    target.cache_write_bytes += source.cache_write_bytes;
}

bool network_configuration_failure(std::string_view reason) {
    return reason == "download_proxy_invalid" ||
        reason == "download_proxy_dns_failed" ||
        reason == "download_proxy_authentication_failed" ||
        reason == "download_proxy_connection_failed" ||
        reason == "download_dns_failed" ||
        reason == "download_connection_failed" ||
        reason == "download_tls_failed" ||
        reason == "download_timeout";
}

std::string host_architecture() {
#if defined(__x86_64__) || defined(_M_X64)
    return "x86_64";
#elif defined(__aarch64__) || defined(_M_ARM64)
    return "aarch64";
#else
    return "unsupported";
#endif
}

std::filesystem::path data_home(std::string* error) {
    std::string base;
#ifdef _WIN32
    if (const char* local = std::getenv("LOCALAPPDATA"); local && *local) base = local;
    else if (const char* app = std::getenv("APPDATA"); app && *app) base = app;
#else
    if (const char* xdg = std::getenv("XDG_DATA_HOME"); xdg && xdg[0] == '/') base = xdg;
    if (base.empty()) {
        if (const char* home = std::getenv("HOME"); home && home[0] == '/')
            base = std::string(home) + "/.local/share";
    }
#endif
    if (base.empty()) {
        if (error) *error = "cannot determine a per-user data directory";
        return {};
    }
    return std::filesystem::path(base);
}

std::filesystem::path install_root(const std::filesystem::path& data_home_override) {
    std::filesystem::path base = data_home_override;
    if (base.empty()) base = data_home();
    if (base.empty()) return {};
    return tst::naming::application_directory(base) / "aurel";
}

std::string detect_driver_version() {
#ifdef _WIN32
    return {};
#else
    {
        std::ifstream file("/proc/driver/nvidia/version");
        if (file) {
            std::string line;
            std::getline(file, line);
            std::istringstream tokens(line);
            std::string token;
            while (tokens >> token) {
                if (valid_driver_version(token)) return token;
            }
        }
    }
    {
        std::ifstream file("/sys/module/nvidia/version");
        if (file) {
            std::string line;
            std::getline(file, line);
            const auto value = trim(line);
            if (valid_driver_version(value)) return value;
        }
    }
    return {};
#endif
}

std::string detect_driver_stack_name() { return detect_driver_stack(); }

std::filesystem::path active_private_library(const std::string& expected_driver_version,
                                             std::string* reason) {
    Manifest manifest;
    std::filesystem::path library;
    bool present = false;
    std::string error;
    if (verify_private_installation({}, expected_driver_version, host_architecture(),
                                    &manifest, &library, present, error)) {
        if (reason) reason->clear();
        return library;
    }
    if (reason) *reason = error;
    return {};
}

Status check_status(const Context& context, const std::filesystem::path& data_directory,
                    bool probe_capabilities, bool resolve_package,
                    const ResolverOptions& options) {
    Status result;
    result.architecture = context.architecture.empty() ? host_architecture() : context.architecture;
    result.driver_version = context.driver_version;
    result.gpu_name = context.gpu_name;
#ifndef _WIN32
    if (context.driver_stack == "wsl2") {
        result.state = "unsupported_platform";
        result.reason = "unsupported_wsl2";
        result.package_status = "unavailable";
        result.package_status_reason = result.reason;
        result.package_status_detail =
            "WSL2 uses the Windows WDDM driver; native Linux NVAPI library is not applicable";
        result.probe_state = "unsupported";
        result.probe_reason = "wsl2_wddm_not_native_linux";
        result.detail = "WSL2 is not native Linux; no Linux thermal library is installed or resolved";
        return result;
    }
#endif
    auto inspection = inspect_system_library();
    result.system_library_available = inspection.present && inspection.trusted;
    result.system_library_reason = inspection.reason;
    Manifest manifest;
    std::filesystem::path library;
    bool present = false;
    std::string verify_error;
    const bool verified = verify_private_installation(data_directory, context.driver_version,
        result.architecture, &manifest, &library, present, verify_error);
    result.private_installed = present;
    result.private_verified = verified;
    result.private_reason = verified ? std::string{} : verify_error;
    if (verified) {
        result.version_key = manifest.version_key;
        result.library_sha256 = manifest.library_sha256;
        result.package_sha256 = manifest.package_sha256;
        result.source_url = manifest.source_url;
        result.notices = manifest.notices;
        result.acquisition_method = manifest.acquisition_method;
        result.package_format = manifest.package_format;
        result.package_filename = manifest.package_filename;
        result.package_version = manifest.package_version;
        result.package_revision = manifest.package_revision;
        result.package_bytes = manifest.package_bytes;
        result.repository_identity = manifest.repository_identity;
        result.repository_url = manifest.repository_url;
        result.signing_key_fingerprint = manifest.signing_key_fingerprint;
        result.signing_key_uid = manifest.signing_key_uid;
        result.repository_metadata_bytes = manifest.repository_metadata_bytes;
        result.metadata_network_bytes = manifest.metadata_network_bytes;
        result.total_network_bytes = manifest.total_network_bytes;
        result.application_payload_bytes = manifest.application_payload_bytes;
        result.network_header_bytes = manifest.network_header_bytes;
        result.network_transport_bytes = manifest.network_transport_bytes;
        result.transport_overhead_bytes = manifest.transport_overhead_bytes;
        result.failed_attempt_bytes = manifest.failed_attempt_bytes;
        result.cache_read_bytes = manifest.cache_read_bytes;
        result.cache_write_bytes = manifest.cache_write_bytes;
        result.network_accounting_complete = manifest.network_accounting_complete;
        result.network_accounting_present = manifest.accounting_present;
        result.installation_duration_ms = manifest.installation_duration_ms;
        result.cache_utilization = manifest.cache_utilization;
        result.fallback_reason = manifest.fallback_reason;
        result.package_status = "installed";
        result.package_status_reason = "private_installation_verified";
        result.package_status_detail = "verified private installation matches the installed driver";
    }
#ifdef _WIN32
    result.state = result.system_library_available ? "windows_system_nvapi_available" :
        "windows_system_nvapi_missing";
    result.reason = result.system_library_available ? "system_nvapi_available" :
        "windows_uses_trusted_system32_only";
    result.package_status = result.system_library_available ? "not_needed" : "unavailable";
    result.package_status_reason = result.reason;
#else
    if (!context.linux_supported) {
        result.state = "unsupported_platform";
        result.reason = "installer_supported_on_linux_only";
    } else if (verified) {
        result.state = "installed_private";
        result.reason = "private_installation_verified";
    } else if (result.system_library_available) {
        result.state = "system_available";
        result.reason = "system_library_available";
        result.package_status = "not_needed";
        result.package_status_reason = result.reason;
    } else if (present) {
        result.state = "private_invalid";
        result.reason = result.private_reason.empty() ? "private_installation_invalid" : result.private_reason;
    } else {
        result.state = "missing";
        result.reason = "system_and_private_library_missing";
    }
    if (resolve_package && !verified && !result.system_library_available &&
        context.linux_supported) {
        const auto resolution = resolve_standalone_package(context, data_directory, options, {});
        result.package_status = resolution.available ? "available" : "unavailable";
        result.package_status_reason = resolution.reason;
        result.package_status_detail = resolution.detail;
        if (resolution.available) {
            result.source_url = resolution.package_url;
            result.package_sha256 = resolution.package_sha256;
            result.package_format = "deb";
            result.package_filename = resolution.package_filename;
            result.package_version = resolution.package_version;
            result.package_revision = resolution.package_revision;
            result.package_bytes = resolution.package_bytes;
            result.repository_identity = resolution.repository_identity;
            result.repository_url = resolution.repository_url;
            result.signing_key_fingerprint = resolution.signing_key_fingerprint;
            result.signing_key_uid = resolution.signing_key_uid;
            result.repository_metadata_bytes = resolution.repository_metadata_bytes;
            result.metadata_network_bytes = resolution.network.metadata_body_bytes;
            result.total_network_bytes = resolution.network.body_bytes;
            result.application_payload_bytes = resolution.network.application_payload_bytes;
            result.network_header_bytes = resolution.network.header_bytes;
            result.network_transport_bytes = resolution.network.transport_bytes();
            result.transport_overhead_bytes = resolution.network.overhead_bytes();
            result.failed_attempt_bytes = resolution.network.failed_attempt_bytes;
            result.cache_read_bytes = resolution.network.cache_read_bytes;
            result.cache_write_bytes = resolution.network.cache_write_bytes;
            result.network_accounting_complete = resolution.network.complete;
            result.network_accounting_present = true;
            result.network = resolution.network;
            result.cache_utilization = resolution.cache_utilization;
        } else {
            result.network = resolution.network;
            result.metadata_network_bytes = resolution.network.metadata_body_bytes;
            result.total_network_bytes = resolution.network.body_bytes;
            result.application_payload_bytes = 0;
            result.network_header_bytes = resolution.network.header_bytes;
            result.network_transport_bytes = resolution.network.transport_bytes();
            result.transport_overhead_bytes = resolution.network.overhead_bytes();
            result.failed_attempt_bytes = resolution.network.failed_attempt_bytes;
            result.cache_read_bytes = resolution.network.cache_read_bytes;
            result.cache_write_bytes = resolution.network.cache_write_bytes;
            result.network_accounting_complete = resolution.network.complete;
            result.network_accounting_present = true;
            result.fallback_reason = resolution.reason;
        }
    } else if (!verified && !result.system_library_available && result.package_status == "unknown") {
        result.package_status = "unresolved";
        result.package_status_reason = "package_metadata_not_queried";
    }
#endif
    if (probe_capabilities && (result.system_library_available || verified ||
                               !verify_error.empty())) {
        ProviderOptions options_probe;
        options_probe.enabled = true;
        options_probe.pci = context.pci;
        options_probe.driver_version = context.driver_version;
        options_probe.driver_stack = context.driver_stack;
        if (verified) options_probe.library_path = library.string();
        const auto telemetry = probe_aurel_thermal(options_probe);
        result.probe_state = telemetry.state;
        result.probe_reason = telemetry.reason;
        result.capability_available = telemetry.state == "available";
        result.hotspot_supported = telemetry.hotspot.valid;
        result.memory_junction_supported = telemetry.memory_junction.valid;
        result.hotspot_reason = telemetry.hotspot.valid
            ? telemetry.hotspot.qualification : telemetry.hotspot.reason;
        result.memory_junction_reason = telemetry.memory_junction.valid
            ? telemetry.memory_junction.qualification : telemetry.memory_junction.reason;
        if (result.capability_available)
            result.detail = "genuine thermal capabilities probed; display-only";
        else
            result.detail = "thermal library loaded but capability/mapping is unavailable: " +
                (telemetry.reason.empty() ? telemetry.state : telemetry.reason);
    } else {
        result.probe_state = "disabled";
    }
    return result;
}

std::string official_package_url(const std::string& driver_version, const std::string& architecture) {
    if (!valid_driver_version(driver_version)) return {};
    std::string platform;
    if (architecture == "x86_64") platform = "Linux-x86_64";
    else if (architecture == "aarch64") platform = "Linux-aarch64";
    else return {};
    return "https://download.nvidia.com/XFree86/" + platform + "/" + driver_version +
        "/NVIDIA-" + platform + "-" + driver_version + ".run";
}

std::string official_checksum_url(const std::string& driver_version, const std::string& architecture) {
    const auto package = official_package_url(driver_version, architecture);
    return package.empty() ? std::string{} : package + ".sha256sum";
}

namespace detail {

bool validate_relative_member_path(std::string_view name, std::string& error) {
    if (name.empty() || name.size() > 1024) {
        error = "archive member path is empty or too long";
        return false;
    }
    if (name.front() == '/' || name.front() == '\\') {
        error = "archive member path is absolute";
        return false;
    }
    if (name.find('\0') != std::string_view::npos ||
        name.find('\n') != std::string_view::npos ||
        name.find('\r') != std::string_view::npos) {
        error = "archive member path contains control characters";
        return false;
    }
    auto trimmed = name;
    while (!trimmed.empty() && trimmed.back() == '/') trimmed.remove_suffix(1);
    if (trimmed.empty()) {
        error = "archive member path is empty";
        return false;
    }
    std::size_t start = 0;
    while (start <= trimmed.size()) {
        const auto slash = trimmed.find('/', start);
        const auto part = trimmed.substr(start, slash == std::string_view::npos ? std::string_view::npos : slash - start);
        if (part.empty() || part == "." || part == "..") {
            error = "archive member path contains traversal or empty component";
            return false;
        }
        if (slash == std::string_view::npos) break;
        start = slash + 1;
    }
    return true;
}

bool parse_sha256sum(std::string_view text, std::string_view expected_filename,
                     std::string& digest, std::string& error) {
    if (expected_filename.empty() || expected_filename.find('/') != std::string_view::npos) {
        error = "unexpected package filename";
        return false;
    }
    bool found = false;
    std::size_t start = 0;
    while (start <= text.size()) {
        const auto newline = text.find('\n', start);
        auto line = text.substr(start, newline == std::string_view::npos ? std::string_view::npos : newline - start);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        if (!line.empty()) {
            if (found) { error = "checksum file has multiple entries"; return false; }
            const auto split = line.find_first_of(" \t");
            if (split == std::string_view::npos) {
                error = "checksum file line is malformed";
                return false;
            }
            auto hash = line.substr(0, split);
            auto filename = line.substr(split);
            while (!filename.empty() && (filename.front() == ' ' || filename.front() == '\t'))
                filename.remove_prefix(1);
            if (!filename.empty() && filename.front() == '*') filename.remove_prefix(1);
            while (!filename.empty() && (filename.back() == ' ' || filename.back() == '\t'))
                filename.remove_suffix(1);
            if (!all_hex(hash, 64, false) || filename != expected_filename) {
                error = "checksum file entry does not match the expected package";
                return false;
            }
            digest = lower_ascii(std::string(hash));
            found = true;
        }
        if (newline == std::string_view::npos) break;
        start = newline + 1;
    }
    if (!found) { error = "checksum file is empty"; return false; }
    return true;
}

bool validate_elf_library(const std::filesystem::path& path, const std::string& architecture,
                          const std::string& driver_version, std::string& error) {
    if (!valid_driver_version(driver_version) || !valid_architecture(architecture)) {
        error = "library validation identity is invalid";
        return false;
    }
    std::error_code ec;
    const auto size = std::filesystem::file_size(path, ec);
    if (ec || size < 64 || size > kMaxLibraryBytes) {
        error = "thermal library has an invalid size";
        return false;
    }
    std::string contents;
    if (!read_bounded_file(path, kMaxLibraryBytes, contents, error)) return false;
    const auto* data = reinterpret_cast<const unsigned char*>(contents.data());
    if (contents.size() < 64 || data[0] != 0x7f || data[1] != 'E' || data[2] != 'L' || data[3] != 'F') {
        error = "thermal library is not an ELF file";
        return false;
    }
    const unsigned char elf_class = data[4];
    const unsigned char elf_data = data[5];
    const auto read_u16 = [&](std::size_t offset) {
        return static_cast<unsigned>(data[offset]) | (static_cast<unsigned>(data[offset + 1]) << 8);
    };
    const unsigned type = read_u16(16);
    const unsigned machine = read_u16(18);
    const unsigned expected_machine = architecture == "x86_64" ? 62u : 183u;
    if (elf_class != 2 || elf_data != 1 || type != 3 || machine != expected_machine) {
        error = "thermal library ELF class, type or architecture does not match this host";
        return false;
    }
    if (contents.find(driver_version) == std::string::npos) {
        error = "thermal library does not carry the expected driver version identity";
        return false;
    }
    return true;
}

bool validate_package_file(const std::filesystem::path& path, std::string& error) {
    return secure_regular_file_common(path, kMaxPackageBytes, error);
}

bool parse_package_header(const std::filesystem::path& package, const std::string& driver_version,
                          const std::string& architecture, std::uint64_t& payload_offset,
                          std::string& error) {
    if (!valid_driver_version(driver_version) || !valid_architecture(architecture)) {
        error = "requested driver version or architecture is invalid";
        return false;
    }
    if (!validate_package_file(package, error)) return false;
#ifndef _WIN32
    Fd fd;
    struct stat st {};
    if (!open_secure_regular(package, fd, st, error, false)) return false;
    std::string header_prefix;
    {
        const auto limit = std::min<std::uint64_t>(static_cast<std::uint64_t>(st.st_size),
                                                   256 * 1024);
        header_prefix.resize(static_cast<std::size_t>(limit));
        std::size_t filled = 0;
        while (filled < header_prefix.size()) {
            const auto n = ::read(fd.value, header_prefix.data() + filled,
                                  header_prefix.size() - filled);
            if (n > 0) { filled += static_cast<std::size_t>(n); continue; }
            if (n < 0 && errno == EINTR) continue;
            break;
        }
        header_prefix.resize(filled);
    }
    const auto end_marker = header_prefix.find("END_OF_STUB\n");
    if (end_marker == std::string::npos) {
        error = "driver package does not contain a makeself header";
        return false;
    }
    if (header_prefix.rfind("#!", 0) != 0 || header_prefix.find("/bin/sh") == std::string::npos) {
        error = "driver package header is not a shell makeself stub";
        return false;
    }
    std::string skip_text, skip_decompress, size_decompress, version_string, target_arch, label;
    std::size_t start = 0;
    while (start < end_marker) {
        const auto newline = header_prefix.find('\n', start);
        const auto line = header_prefix.substr(start, newline == std::string::npos ? std::string::npos : newline - start);
        start = newline == std::string::npos ? end_marker : newline + 1;
        const auto equals = line.find('=');
        if (equals == std::string::npos) continue;
        const auto key = line.substr(0, equals);
        const auto value = strip_quotes(line.substr(equals + 1));
        if (key == "skip") skip_text = value;
        else if (key == "skip_decompress") skip_decompress = value;
        else if (key == "size_decompress") size_decompress = value;
        else if (key == "version_string") version_string = value;
        else if (key == "TARGET_ARCH") target_arch = value;
        else if (key == "label") label = value;
    }
    std::uint64_t skip = 0;
    if (skip_text.empty() || skip_text.find_first_not_of("0123456789") != std::string::npos) {
        error = "driver package skip field is invalid";
        return false;
    }
    try { skip = std::stoull(skip_text); } catch (...) {
        error = "driver package skip field overflows";
        return false;
    }
    if (skip == 0 || skip > 1000000) {
        error = "driver package skip field is outside bounds";
        return false;
    }
    if (skip_decompress.empty() || size_decompress.empty() ||
        skip_decompress.find_first_not_of("0123456789") != std::string::npos ||
        size_decompress.find_first_not_of("0123456789") != std::string::npos) {
        error = "driver package decompressor metadata is invalid";
        return false;
    }
    if (version_string != driver_version) {
        error = "driver package version does not match the installed driver";
        return false;
    }
    if (!target_arch.empty() && target_arch != architecture) {
        error = "driver package architecture does not match this host";
        return false;
    }
    if (!label.empty() && label.find(driver_version) == std::string::npos) {
        error = "driver package label does not identify the installed driver";
        return false;
    }
    // Scan newlines up to a bounded header region. The embedded decompressor
    // ELF is counted by makeself, so binary newlines are intentionally counted.
    if (::lseek(fd.value, 0, SEEK_SET) != 0) {
        error = "cannot seek driver package";
        return false;
    }
    std::uint64_t newline_count = 0;
    std::uint64_t offset = 0;
    std::array<char, 65536> buffer{};
    bool found = false;
    if (skip == 1) {
        payload_offset = 0;
        found = true;
    }
    while (!found && offset < static_cast<std::uint64_t>(st.st_size) &&
           offset <= kMaxHeaderScanBytes) {
        const auto n = ::read(fd.value, buffer.data(), buffer.size());
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        for (ssize_t i = 0; i < n; ++i) {
            ++offset;
            if (buffer[static_cast<std::size_t>(i)] == '\n') {
                ++newline_count;
                if (newline_count == skip - 1) {
                    payload_offset = offset;
                    found = true;
                    break;
                }
            }
        }
    }
    if (!found || payload_offset + 4 > static_cast<std::uint64_t>(st.st_size)) {
        error = "driver package payload offset could not be located";
        return false;
    }
    unsigned char magic[4]{};
    if (::lseek(fd.value, static_cast<off_t>(payload_offset), SEEK_SET) < 0 ||
        ::read(fd.value, magic, 4) != 4 ||
        magic[0] != 0x28 || magic[1] != 0xb5 || magic[2] != 0x2f || magic[3] != 0xfd) {
        error = "driver package payload is not a zstd archive";
        return false;
    }
    return true;
#else
    (void)package; (void)driver_version; (void)architecture; (void)payload_offset;
    error = "advanced thermal installer extraction is supported on Linux only";
    return false;
#endif
}

bool extract_package_payload(const std::filesystem::path& package, std::uint64_t payload_offset,
                             const std::filesystem::path& destination,
                             const std::string& driver_version, const std::string& architecture,
                             const std::string& zstd_executable, unsigned timeout_ms,
                             std::vector<std::string>& notices, std::string& error) {
#ifdef _WIN32
    (void)package; (void)payload_offset; (void)destination; (void)driver_version;
    (void)architecture; (void)zstd_executable; (void)timeout_ms; (void)notices;
    error = "advanced thermal installer extraction is supported on Linux only";
    return false;
#else
    if (!validate_package_file(package, error)) return false;
    std::string zstd_error;
    const auto zstd = find_zstd(zstd_executable, zstd_error);
    if (zstd.empty()) { error = zstd_error; return false; }
    int out_pipe[2]{-1, -1}, err_pipe[2]{-1, -1};
    if (::pipe(out_pipe) != 0 || ::pipe(err_pipe) != 0) {
        error = "cannot create extraction pipes";
        if (out_pipe[0] >= 0) { ::close(out_pipe[0]); ::close(out_pipe[1]); }
        if (err_pipe[0] >= 0) { ::close(err_pipe[0]); ::close(err_pipe[1]); }
        return false;
    }
    const pid_t child = ::fork();
    if (child < 0) {
        error = "cannot start zstd extraction";
        ::close(out_pipe[0]); ::close(out_pipe[1]);
        ::close(err_pipe[0]); ::close(err_pipe[1]);
        return false;
    }
    if (child == 0) {
        ::setpgid(0, 0);
        const int package_fd = ::open(package.c_str(),
                                      O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
        if (package_fd < 0) ::_exit(126);
        if (::lseek(package_fd, static_cast<off_t>(payload_offset), SEEK_SET) < 0) ::_exit(126);
        ::dup2(package_fd, STDIN_FILENO);
        ::dup2(out_pipe[1], STDOUT_FILENO);
        ::dup2(err_pipe[1], STDERR_FILENO);
        ::close(package_fd);
        ::close(out_pipe[0]); ::close(out_pipe[1]);
        ::close(err_pipe[0]); ::close(err_pipe[1]);
        char* argv[] = {const_cast<char*>(zstd.c_str()),
                        const_cast<char*>("-d"), const_cast<char*>("-c"), nullptr};
        char* envp[] = {const_cast<char*>("PATH=/usr/bin:/bin"),
                        const_cast<char*>("LC_ALL=C"), nullptr};
        ::execve(zstd.c_str(), argv, envp);
        ::_exit(127);
    }
    ::setpgid(child, child);
    ::close(out_pipe[1]);
    ::close(err_pipe[1]);
    ChildGuard guard;
    guard.pid = child;
    guard.active = true;
    Stream stream;
    stream.out.reset(out_pipe[0]);
    stream.err.reset(err_pipe[0]);
    stream.deadline = Clock::now() + std::chrono::milliseconds(timeout_ms);
    // The extraction deadline must also be bounded by the absolute maximum.
    if (timeout_ms == 0 || timeout_ms > kExtractionTimeoutSeconds * 1000)
        stream.deadline = Clock::now() + std::chrono::seconds(kExtractionTimeoutSeconds);

    bool have_library = false;
    bool have_license = false;
    bool have_readme = false;
    std::string longname;
    bool have_longname = false;
    std::uint64_t total_skipped = 0;
    std::uint64_t entries = 0;

    auto discard_blocks = [&](std::uint64_t size, std::uint64_t& total, std::string& err) {
        if (!stream.drain_payload(size, total, err)) return false;
        const auto padding = (512 - (size % 512)) % 512;
        return padding == 0 || stream.drain_payload(padding, total, err);
    };

    for (;;) {
        std::array<unsigned char, 512> header{};
        if (!stream.read_exact(header.data(), header.size(), error)) {
            error += stream.stderr_text.empty() ? std::string{} : ": " + stream.stderr_text;
            return false;
        }
        bool all_zero = true;
        for (const auto byte : header) if (byte != 0) { all_zero = false; break; }
        if (all_zero) break;
        std::string member_name, parse_error;
        std::uint64_t size = 0;
        char type = '0';
        if (!parse_tar_header(header, member_name, size, type, parse_error)) {
            error = parse_error;
            return false;
        }
        if (type == 'L') {
            if (size == 0 || size > 4096 || have_longname) {
                error = "archive GNU longname is invalid";
                return false;
            }
            std::vector<unsigned char> data(static_cast<std::size_t>(size));
            if (!stream.read_exact(data.data(), data.size(), error)) return false;
            const auto padding = (512 - (size % 512)) % 512;
            if (padding) {
                std::array<unsigned char, 512> pad{};
                if (!stream.read_exact(pad.data(), padding, error)) return false;
            }
            if (!parse_gnu_longname(data, longname, error)) return false;
            have_longname = true;
            continue;
        }
        if (have_longname) {
            member_name = longname;
            have_longname = false;
            longname.clear();
        }
        if (type == '5' && (member_name == "./" || member_name == ".")) {
            if (!discard_blocks(0, total_skipped, error)) return false;
            continue;
        }
        if (type != '0' && type != '5') {
            error = std::string("archive member type is not permitted: ") +
                (type >= 32 && type < 127 ? std::string(1, type) : std::string("control"));
            return false;
        }
        if (++entries > kMaxTarEntries) {
            error = "archive has too many members";
            return false;
        }
        if (!validate_relative_member_path(member_name, error)) return false;
        std::string normalized = member_name;
        while (!normalized.empty() && normalized.back() == '/') normalized.pop_back();
        if (type == '5') {
            if (!discard_blocks(0, total_skipped, error)) return false;
            continue;
        }
        if (size > kMaxTarMemberBytes) {
            error = "archive member exceeds extraction size bound";
            return false;
        }
        if (stream.consumed + size + 512 > kMaxTarStreamBytes) {
            error = "archive stream exceeds extraction size bound";
            return false;
        }
        const bool is_library = normalized == detail::kPackageTarget;
        const bool is_license = normalized == detail::kLicenseTarget;
        const bool is_readme = normalized == detail::kReadmeTarget;
        if (is_library && have_library) { error = "archive contains duplicate thermal library"; return false; }
        if (is_license && have_license) { error = "archive contains duplicate license"; return false; }
        if (is_readme && have_readme) { error = "archive contains duplicate readme"; return false; }
        if (is_library && size > kMaxLibraryBytes) {
            error = "thermal library exceeds size bound";
            return false;
        }
        const auto target_path = destination / std::filesystem::path(normalized);
        if (is_library || is_license || is_readme) {
            const int fd = ::open(target_path.c_str(),
                                  O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
            if (fd < 0) {
                error = std::string("cannot create extracted file: ") + std::strerror(errno);
                return false;
            }
            Fd file_fd(fd);
            std::uint64_t remaining = size;
            std::array<unsigned char, 65536> buffer{};
            while (remaining > 0) {
                const auto chunk = static_cast<std::size_t>(std::min<std::uint64_t>(remaining, buffer.size()));
                if (!stream.read_exact(buffer.data(), chunk, error)) {
                    ::unlink(target_path.c_str());
                    return false;
                }
                std::size_t written = 0;
                while (written < chunk) {
                    const auto n = ::write(file_fd.value, buffer.data() + written, chunk - written);
                    if (n > 0) { written += static_cast<std::size_t>(n); continue; }
                    if (n < 0 && errno == EINTR) continue;
                    error = std::string("cannot write extracted file: ") + std::strerror(errno);
                    ::unlink(target_path.c_str());
                    return false;
                }
                remaining -= chunk;
            }
            if (::fsync(file_fd.value) != 0) {
                error = "cannot sync extracted file";
                ::unlink(target_path.c_str());
                return false;
            }
            const auto padding = (512 - (size % 512)) % 512;
            if (padding) {
                std::array<unsigned char, 512> pad{};
                if (!stream.read_exact(pad.data(), padding, error)) {
                    ::unlink(target_path.c_str());
                    return false;
                }
            }
            if (is_library) have_library = true;
            if (is_license) have_license = true;
            if (is_readme) have_readme = true;
        } else {
            if (!discard_blocks(size, total_skipped, error)) return false;
        }
    }
    if (!have_library || !have_license) {
        error = "official package is missing the thermal library or NVIDIA license notice";
        guard.stop();
        return false;
    }
    notices.clear();
    notices.push_back(detail::kLicenseTarget);
    if (have_readme) notices.push_back(detail::kReadmeTarget);
    if (guard.active) {
        int status = 0;
        if (!guard.wait_exit(status, 1000)) {
            guard.stop();
            error = "archive decompressor did not exit after extraction";
            return false;
        }
        if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
            error = "archive decompressor failed";
            return false;
        }
    }
    if (!detail::validate_elf_library(destination / detail::kPackageTarget, architecture,
                                      driver_version, error)) return false;
    return true;
#endif
}
bool parse_deb_version(std::string_view version, std::string& upstream_version,
                       std::string& revision, std::string& error) {
    upstream_version.clear();
    revision.clear();
    if (version.empty() || version.size() > 64) {
        error = "Debian package version is empty or too long";
        return false;
    }
    for (const char c : version) {
        if (static_cast<unsigned char>(c) < 33 || static_cast<unsigned char>(c) == 127) {
            error = "Debian package version contains invalid characters";
            return false;
        }
    }
    std::string_view body = version;
    const auto colon = body.find(':');
    if (colon != std::string_view::npos) {
        std::uint64_t epoch = 0;
        if (colon == 0 || !parse_decimal_u64(body.substr(0, colon), epoch) || epoch > 999999999ULL) {
            error = "Debian package epoch is invalid";
            return false;
        }
        body.remove_prefix(colon + 1);
    }
    const auto dash = body.find_last_of('-');
    if (dash == std::string_view::npos || dash == 0 || dash + 1 >= body.size()) {
        error = "Debian package version lacks a numeric revision";
        return false;
    }
    const auto upstream = body.substr(0, dash);
    const auto revision_text = body.substr(dash + 1);
    std::uint64_t revision_number = 0;
    if (!parse_decimal_u64(revision_text, revision_number) || revision_text.size() > 9) {
        error = "Debian package revision is not numeric";
        return false;
    }
    if (!valid_driver_version(upstream)) {
        error = "Debian package upstream version is not a driver version";
        return false;
    }
    upstream_version.assign(upstream);
    revision.assign(revision_text);
    return true;
}

bool parse_repository_inrelease(std::string_view text, const std::string& expected_architecture,
                                InReleaseMetadata& out, std::string& error) {
    out = {};
    if (text.empty() || text.size() > kMaxInReleaseBytes) {
        error = "repository metadata is empty or exceeds its bound";
        return false;
    }
    if (text.find('\0') != std::string_view::npos) {
        error = "repository metadata contains NUL bytes";
        return false;
    }
    std::set<std::string> top_fields;
    std::set<std::string> seen_filenames;
    std::string section;
    bool have_sha256 = false;
    std::size_t start = 0;
    std::size_t lines = 0;
    while (start <= text.size()) {
        const auto newline = text.find('\n', start);
        auto line = text.substr(start, newline == std::string_view::npos ? std::string_view::npos : newline - start);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        if (++lines > 10000 || line.size() > 8192) {
            error = "repository metadata has excessive line bounds";
            return false;
        }
        if (!line.empty() && (line.front() == ' ' || line.front() == '\t')) {
            if (section != "MD5Sum" && section != "SHA1" && section != "SHA256") {
                error = "repository metadata has an unexpected continuation line";
                return false;
            }
            const auto entry = trim(line);
            std::istringstream fields(entry);
            std::string digest, size_text, filename, extra;
            if (!(fields >> digest >> size_text >> filename) || (fields >> extra) ||
                !angled_valid_filename(filename)) {
                error = "repository metadata has a malformed hash entry";
                return false;
            }
            const std::size_t expected_length = section == "MD5Sum" ? 32 :
                section == "SHA1" ? 40 : 64;
            std::string normalized_digest = lower_ascii(digest);
            if (!all_hex(normalized_digest, expected_length, true)) {
                error = "repository metadata hash entry has an invalid digest";
                return false;
            }
            std::uint64_t size = 0;
            if (!parse_decimal_u64(size_text, size) || size == 0 ||
                size > kMaxPackagesIndexBytes) {
                error = "repository metadata hash entry has an invalid size";
                return false;
            }
            if (section == "SHA256") {
                if (!seen_filenames.insert(filename).second) {
                    error = "repository metadata has duplicate SHA256 entries";
                    return false;
                }
                out.sha256_entries.push_back({filename, normalized_digest, size});
                have_sha256 = true;
            }
        } else {
            section.clear();
            if (!line.empty()) {
                const auto colon = line.find(':');
                if (colon == std::string_view::npos || colon == 0) {
                    error = "repository metadata line is malformed";
                    return false;
                }
                const auto key = trim(line.substr(0, colon));
                const auto value = trim(line.substr(colon + 1));
                if (key.empty() || key.size() > 64) {
                    error = "repository metadata field name is invalid";
                    return false;
                }
                for (const char c : key) {
                    if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                          (c >= '0' && c <= '9') || c == '-')) {
                        error = "repository metadata field name contains invalid characters";
                        return false;
                    }
                }
                if (!top_fields.insert(key).second) {
                    error = "repository metadata has duplicate fields";
                    return false;
                }
                if (key == "MD5Sum" || key == "SHA1" || key == "SHA256") {
                    if (!value.empty()) {
                        error = "repository metadata hash section has inline data";
                        return false;
                    }
                    section = key;
                } else if (key == "Origin") {
                    out.origin = value;
                } else if (key == "Label") {
                    out.label = value;
                } else if (key == "Architecture") {
                    out.architecture = value;
                } else if (key == "Date") {
                    out.date_text = value;
                } else if (key == "Valid-Until") {
                    out.valid_until_text = value;
                } else if (key == "Acquire-By-Hash") {
                    if (lower_ascii(value) != "no") {
                        error = "repository metadata uses unsupported Acquire-By-Hash mode";
                        return false;
                    }
                }
            }
        }
        if (newline == std::string_view::npos) break;
        start = newline + 1;
    }
    if (out.origin != "NVIDIA" || out.label != "NVIDIA CUDA" ||
        out.architecture != expected_architecture) {
        error = "repository metadata identity does not match the expected NVIDIA repository";
        return false;
    }
    if (out.date_text.empty() || !parse_rfc2822_date(out.date_text, out.date_epoch, error))
        return false;
    if (!out.valid_until_text.empty()) {
        if (!parse_rfc2822_date(out.valid_until_text, out.valid_until_epoch, error)) return false;
        out.has_valid_until = true;
        if (out.valid_until_epoch < out.date_epoch) {
            error = "repository metadata Valid-Until precedes its Date";
            return false;
        }
    }
    if (!have_sha256) {
        error = "repository metadata has no SHA256 index";
        return false;
    }
    return true;
}

bool parse_packages_index(std::string_view index, const std::string& package_architecture,
                          const std::string& driver_version, PackageMatch& match,
                          std::string& error, std::string& reason) {
    match = {};
    error.clear();
    reason.clear();
    if (index.empty() || index.size() > kMaxPackagesIndexBytes) {
        error = "package index is empty or exceeds its bound";
        reason = "repository_metadata_invalid";
        return false;
    }
    if (index.find('\0') != std::string_view::npos) {
        error = "package index contains NUL bytes";
        reason = "repository_metadata_invalid";
        return false;
    }
    auto finish_stanza = [&](const std::map<std::string, std::string>& fields) -> bool {
        if (fields.empty()) return true;
        const auto package_it = fields.find("Package");
        if (package_it == fields.end() || package_it->second.empty()) {
            error = "package index stanza has no Package field";
            reason = "repository_metadata_invalid";
            return false;
        }
        const auto& package = package_it->second;
        if (package.find_first_of(" \t\r\n") != std::string::npos) {
            error = "package index Package name is invalid";
            reason = "repository_metadata_invalid";
            return false;
        }
        if (package != "libnvidia-api1") return true;
        const auto version_it = fields.find("Version");
        const auto arch_it = fields.find("Architecture");
        const auto filename_it = fields.find("Filename");
        const auto size_it = fields.find("Size");
        const auto sha_it = fields.find("SHA256");
        if (version_it == fields.end() || arch_it == fields.end() ||
            filename_it == fields.end() || size_it == fields.end() || sha_it == fields.end()) {
            error = "libnvidia-api1 stanza lacks required metadata fields";
            reason = "package_metadata_malformed";
            return false;
        }
        std::string upstream, revision, version_error;
        if (!parse_deb_version(version_it->second, upstream, revision, version_error)) {
            error = version_error;
            reason = "package_metadata_malformed";
            return false;
        }
        std::string filename = filename_it->second;
        if (filename.rfind("./", 0) == 0) filename.erase(0, 2);
        if (!angled_valid_filename(filename) || filename.find(':') != std::string::npos ||
            filename != "libnvidia-api1_" + version_it->second + "_" + arch_it->second + ".deb") {
            error = "libnvidia-api1 package filename is malformed";
            reason = "package_metadata_malformed";
            return false;
        }
        std::uint64_t size = 0;
        if (!parse_decimal_u64(size_it->second, size) || size == 0 ||
            size > kMaxDebPackageBytes) {
            error = "libnvidia-api1 package size is invalid";
            reason = "package_metadata_malformed";
            return false;
        }
        const auto digest = lower_ascii(sha_it->second);
        if (!all_hex(digest, 64, true)) {
            error = "libnvidia-api1 package SHA256 is invalid";
            reason = "package_metadata_malformed";
            return false;
        }
        std::string depends;
        if (const auto depends_it = fields.find("Depends"); depends_it != fields.end())
            depends = depends_it->second;
        if (depends.size() > 2048) {
            error = "libnvidia-api1 package dependency metadata exceeds bounds";
            reason = "package_metadata_malformed";
            return false;
        }
        if (arch_it->second != package_architecture || upstream != driver_version) return true;
        std::uint64_t revision_number = 0;
        if (!parse_decimal_u64(revision, revision_number)) {
            error = "libnvidia-api1 package revision is invalid";
            reason = "package_metadata_malformed";
            return false;
        }
        PackageMatch candidate;
        candidate.package = package;
        candidate.version = version_it->second;
        candidate.upstream_version = upstream;
        candidate.revision = revision;
        candidate.architecture = arch_it->second;
        candidate.filename = filename;
        candidate.sha256 = digest;
        candidate.depends = depends;
        candidate.size = size;
        if (match.package.empty()) {
            match = std::move(candidate);
            return true;
        }
        std::uint64_t current_revision = 0;
        (void)parse_decimal_u64(match.revision, current_revision);
        if (revision_number > current_revision) {
            match = std::move(candidate);
        } else if (revision_number == current_revision) {
            error = "package index contains duplicate or conflicting package entries";
            reason = "ambiguous_package_metadata";
            return false;
        }
        return true;
    };

    std::map<std::string, std::string> fields;
    std::set<std::string> field_names;
    std::string current_field;
    std::size_t start = 0;
    std::size_t lines = 0;
    while (start <= index.size()) {
        const auto newline = index.find('\n', start);
        auto line = index.substr(start, newline == std::string_view::npos ? std::string_view::npos : newline - start);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        if (++lines > 4000000 || line.size() > 8192) {
            error = "package index has excessive line bounds";
            reason = "repository_metadata_invalid";
            return false;
        }
        for (const char c : line) {
            const auto byte = static_cast<unsigned char>(c);
            if ((byte < 32 && c != '\t') || byte == 127) {
                error = "package index contains control characters";
                reason = "repository_metadata_invalid";
                return false;
            }
        }
        if (line.empty()) {
            if (!finish_stanza(fields)) return false;
            fields.clear();
            field_names.clear();
            current_field.clear();
        } else if (line.front() == ' ' || line.front() == '\t') {
            if (current_field.empty()) {
                error = "package index has an orphan continuation line";
                reason = "repository_metadata_invalid";
                return false;
            }
            if (fields.count(current_field)) {
                auto& value = fields[current_field];
                const auto addition = trim(line);
                if (value.size() + addition.size() + 1 > 65536) {
                    error = "package index field exceeds bounds";
                    reason = "repository_metadata_invalid";
                    return false;
                }
                value.push_back('\n');
                value += addition;
            }
        } else {
            const auto colon = line.find(':');
            if (colon == std::string_view::npos || colon == 0) {
                error = "package index line is malformed";
                reason = "repository_metadata_invalid";
                return false;
            }
            const auto key = trim(line.substr(0, colon));
            if (key.empty() || key.size() > 64) {
                error = "package index field name is invalid";
                reason = "repository_metadata_invalid";
                return false;
            }
            for (const char c : key) {
                if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                      (c >= '0' && c <= '9') || c == '-')) {
                    error = "package index field name contains invalid characters";
                    reason = "repository_metadata_invalid";
                    return false;
                }
            }
            if (!field_names.insert(key).second) {
                error = "package index has duplicate fields in a stanza";
                reason = "repository_metadata_invalid";
                return false;
            }
            current_field = key;
            if (key == "Package" || key == "Version" || key == "Architecture" ||
                key == "Filename" || key == "Size" || key == "SHA256" || key == "Depends") {
                auto value = trim(line.substr(colon + 1));
                if (value.size() > 65536) {
                    error = "package index field exceeds bounds";
                    reason = "repository_metadata_invalid";
                    return false;
                }
                fields.emplace(key, std::move(value));
            }
        }
        if (newline == std::string_view::npos) break;
        start = newline + 1;
    }
    if (!fields.empty() && !finish_stanza(fields)) return false;
    if (match.package.empty()) {
        reason = "package_version_unavailable";
        error = "no libnvidia-api1 " + package_architecture + " package for exact driver version " +
            driver_version;
        return false;
    }
    return true;
}

bool verify_repository_signature(const std::filesystem::path& gpgv_executable,
                                 const std::filesystem::path& keyring_path,
                                 const std::filesystem::path& inrelease_path,
                                 const std::filesystem::path& verified_output,
                                 const std::vector<std::string>& allowed_fingerprints,
                                 unsigned timeout_ms,
                                 std::string& signing_fingerprint,
                                 std::string& signing_uid,
                                 std::string& error) {
#ifndef _WIN32
    signing_fingerprint.clear();
    signing_uid.clear();
    if (gpgv_executable.empty() || gpgv_executable.string().front() != '/' ||
        keyring_path.empty() || inrelease_path.empty() || verified_output.empty() ||
        allowed_fingerprints.empty()) {
        error = "signature verification parameters are incomplete";
        return false;
    }
    std::set<std::string> pinned;
    for (const auto& item : allowed_fingerprints) {
        const auto normalized = normalize_fingerprint(item);
        if (normalized.empty()) { error = "pinned signing fingerprint is invalid"; return false; }
        pinned.insert(normalized);
    }
    std::string home_template = (verified_output.parent_path() / "gpgv-home-XXXXXX").string();
    std::vector<char> home_chars(home_template.begin(), home_template.end());
    home_chars.push_back('\0');
    const char* home_ptr = ::mkdtemp(home_chars.data());
    if (!home_ptr) { error = "cannot create verification home"; return false; }
    const std::filesystem::path home(home_ptr);
    (void)::chmod(home.c_str(), 0700);
    struct HomeCleanup {
        std::filesystem::path path;
        ~HomeCleanup() { std::error_code ec; std::filesystem::remove_all(path, ec); }
    } cleanup{home};

    std::vector<std::string> args = {
        "--homedir", home.string(),
        "--keyring", keyring_path.string(),
        "--status-fd", "1",
        "--output", verified_output.string(),
        inrelease_path.string()};
    std::string status_text, stderr_text, run_error;
    int exit_code = -1;
    if (!run_capture(gpgv_executable.string(), args, std::nullopt,
                     {"PATH=/usr/bin:/bin", "LC_ALL=C", "GNUPGHOME=" + home.string()},
                     status_text, stderr_text, 128 * 1024, timeout_ms, exit_code, run_error)) {
        error = run_error.empty() ? "signature helper failed" : run_error;
        return false;
    }
    bool saw_valid = false;
    bool invalid = false;
    std::string invalid_reason;
    std::size_t start = 0;
    while (start <= status_text.size()) {
        const auto newline = status_text.find('\n', start);
        auto line = status_text.substr(start, newline == std::string::npos ? std::string::npos : newline - start);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        constexpr std::string_view prefix = "[GNUPG:] ";
        if (line.rfind(prefix, 0) == 0) {
            const auto body = line.substr(prefix.size());
            const auto space = body.find(' ');
            const auto tag = body.substr(0, space);
            const auto rest = space == std::string::npos ? std::string{} : body.substr(space + 1);
            if (tag == "VALIDSIG") {
                if (saw_valid) {
                    error = "multiple signatures are present";
                    return false;
                }
                std::istringstream tokens(rest);
                std::vector<std::string> parts;
                std::string token;
                while (tokens >> token) parts.push_back(token);
                if (parts.size() < 9) { error = "VALIDSIG status is malformed"; return false; }
                const auto fingerprint = normalize_fingerprint(parts.front());
                const auto primary = normalize_fingerprint(parts.size() >= 10 ? parts.back() : parts.front());
                if (fingerprint.empty() || primary.empty()) {
                    error = "VALIDSIG fingerprint is invalid";
                    return false;
                }
                if (!pinned.count(fingerprint) || !pinned.count(primary)) {
                    error = "repository signing identity is not pinned (possible NVIDIA key rotation; update TST Swap Miner)";
                    return false;
                }
                signing_fingerprint = fingerprint;
                saw_valid = true;
            } else if (tag == "GOODSIG") {
                const auto first_space = rest.find(' ');
                if (first_space != std::string::npos) {
                    auto uid = trim(rest.substr(first_space + 1));
                    for (auto& c : uid) {
                        if (static_cast<unsigned char>(c) < 32) c = ' ';
                    }
                    if (uid.size() > 256) uid.resize(256);
                    signing_uid = std::move(uid);
                }
            } else if (tag == "EXPKEYSIG" || tag == "SIGEXPIRED" || tag == "KEYEXPIRED") {
                invalid = true;
                invalid_reason = "repository signing key is expired";
            } else if (tag == "REVKEYSIG" || tag == "KEYREVOKED") {
                invalid = true;
                invalid_reason = "repository signing key is revoked";
            } else if (tag == "BADSIG" || tag == "ERRSIG" || tag == "NO_PUBKEY" ||
                       tag == "EXPSIG" || tag == "NODATA" || tag == "UNEXPECTED") {
                invalid = true;
                if (invalid_reason.empty()) invalid_reason = "repository signature is not valid";
            }
        }
        if (newline == std::string::npos) break;
        start = newline + 1;
    }
    if (exit_code != 0 || invalid || !saw_valid) {
        if (!invalid_reason.empty()) error = invalid_reason;
        else if (exit_code != 0) error = "gpgv rejected repository metadata (exit " +
            std::to_string(exit_code) + ")";
        else error = "repository metadata has no valid signature";
        return false;
    }
    (void)::chmod(verified_output.c_str(), 0600);
    std::error_code ec;
    const auto status = std::filesystem::symlink_status(verified_output, ec);
    const auto verified_size = std::filesystem::file_size(verified_output, ec);
    if (ec || !std::filesystem::is_regular_file(status) || verified_size == 0 ||
        verified_size > kMaxInReleaseBytes) {
        error = "verified repository metadata is unavailable";
        return false;
    }
    return true;
#else
    (void)gpgv_executable; (void)keyring_path; (void)inrelease_path;
    (void)verified_output; (void)allowed_fingerprints; (void)timeout_ms;
    signing_fingerprint.clear();
    signing_uid.clear();
    error = "repository signature verification is supported on Linux only";
    return false;
#endif
}

#ifndef _WIN32
namespace {

bool read_fd_exact(int fd, void* data, std::size_t bytes, std::string& error) {
    auto* out = static_cast<unsigned char*>(data);
    std::size_t filled = 0;
    while (filled < bytes) {
        const auto n = ::read(fd, out + filled, bytes - filled);
        if (n > 0) { filled += static_cast<std::size_t>(n); continue; }
        if (n < 0 && errno == EINTR) continue;
        error = n == 0 ? "package archive is truncated" : "package archive read failed";
        return false;
    }
    return true;
}

bool write_fd_all(int fd, const void* data, std::size_t bytes, std::string& error) {
    const auto* input = static_cast<const unsigned char*>(data);
    std::size_t written = 0;
    while (written < bytes) {
        const auto n = ::write(fd, input + written, bytes - written);
        if (n > 0) { written += static_cast<std::size_t>(n); continue; }
        if (n < 0 && errno == EINTR) continue;
        error = std::string("package archive write failed: ") + std::strerror(errno);
        return false;
    }
    return true;
}

struct DebArMember {
    std::uint64_t offset = 0;
    std::uint64_t size = 0;
};

bool parse_deb_ar(const std::filesystem::path& package, DebArMember& data_member,
                  std::string& error) {
    if (!validate_package_file(package, error)) return false;
#ifndef _WIN32
    Fd fd;
    struct stat st {};
    if (!open_secure_regular(package, fd, st, error, false)) return false;
    if (static_cast<std::uint64_t>(st.st_size) > kMaxDebPackageBytes) {
        error = "Debian package exceeds the supported size bound";
        return false;
    }
    const auto file_size = static_cast<std::uint64_t>(st.st_size);
    std::array<unsigned char, 8> magic{};
    if (!read_fd_exact(fd.value, magic.data(), magic.size(), error)) return false;
    constexpr std::array<unsigned char, 8> ar_magic{{'!', '<', 'a', 'r', 'c', 'h', '>', '\n'}};
    if (magic != ar_magic) {
        error = "package is not a Debian ar archive";
        return false;
    }
    std::uint64_t offset = 8;
    std::set<std::string> seen;
    bool have_debian_binary = false, have_control = false, have_data = false;
    DebArMember debian_member;
    std::size_t members = 0;
    while (offset < file_size) {
        if (++members > kMaxArMembers) {
            error = "package archive has too many members";
            return false;
        }
        if (offset + 60 > file_size) {
            error = "package archive has a truncated member header";
            return false;
        }
        if (::lseek(fd.value, static_cast<off_t>(offset), SEEK_SET) < 0) {
            error = "cannot seek package archive";
            return false;
        }
        std::array<char, 60> header{};
        if (!read_fd_exact(fd.value, header.data(), header.size(), error)) return false;
        if (header[58] != '`' || header[59] != '\n') {
            error = "package archive member header is malformed";
            return false;
        }
        std::string name(header.data(), 16);
        while (!name.empty() && (name.back() == ' ' || name.back() == '/')) name.pop_back();
        if (name.find_first_of("/\\ \t\r\n") != std::string::npos || name.empty() ||
            name == "." || name == ".." || name.size() > 64) {
            error = "package archive member name is unsafe";
            return false;
        }
        if (!seen.insert(name).second) {
            error = "package archive contains duplicate members";
            return false;
        }
        std::string size_text(header.data() + 48, 10);
        size_text = trim(size_text);
        std::uint64_t member_size = 0;
        if (!parse_decimal_u64(size_text, member_size) || member_size > file_size) {
            error = "package archive member size is invalid";
            return false;
        }
        const std::uint64_t payload_offset = offset + 60;
        if (payload_offset > file_size || member_size > file_size - payload_offset) {
            error = "package archive member exceeds the package bounds";
            return false;
        }
        if (name == "debian-binary") {
            have_debian_binary = true;
            debian_member = {payload_offset, member_size};
        } else if (name == "control.tar.xz") {
            have_control = true;
        } else if (name == "data.tar.xz") {
            have_data = true;
            data_member = {payload_offset, member_size};
        }
        offset = payload_offset + member_size + (member_size % 2);
        if (offset > file_size) {
            error = "package archive member padding exceeds the package bounds";
            return false;
        }
    }
    if (offset != file_size || !have_debian_binary || !have_control || !have_data) {
        error = "Debian package does not contain the required control and data members";
        return false;
    }
    if (debian_member.size != 4) {
        error = "Debian package debian-binary member is invalid";
        return false;
    }
    if (::lseek(fd.value, static_cast<off_t>(debian_member.offset), SEEK_SET) < 0) {
        error = "cannot seek package archive";
        return false;
    }
    std::array<char, 4> version{};
    if (!read_fd_exact(fd.value, version.data(), version.size(), error)) return false;
    if (std::string_view(version.data(), version.size()) != "2.0\n") {
        error = "unsupported Debian package format version";
        return false;
    }
    return true;
#else
    (void)package; (void)data_member;
    error = "Debian package extraction is supported on Linux only";
    return false;
#endif
}

bool copy_deb_member(const std::filesystem::path& package, const DebArMember& member,
                     const std::filesystem::path& destination, std::string& error) {
#ifndef _WIN32
    Fd fd;
    struct stat st {};
    if (!open_secure_regular(package, fd, st, error, false)) return false;
    const int out = ::open(destination.c_str(),
                           O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (out < 0) {
        error = std::string("cannot create extraction staging file: ") + std::strerror(errno);
        return false;
    }
    Fd out_fd(out);
    if (::lseek(fd.value, static_cast<off_t>(member.offset), SEEK_SET) < 0) {
        error = "cannot seek package archive data member";
        return false;
    }
    std::array<unsigned char, 65536> buffer{};
    std::uint64_t remaining = member.size;
    while (remaining > 0) {
        const auto chunk = static_cast<std::size_t>(std::min<std::uint64_t>(remaining, buffer.size()));
        if (!read_fd_exact(fd.value, buffer.data(), chunk, error)) return false;
        if (!write_fd_all(out_fd.value, buffer.data(), chunk, error)) return false;
        remaining -= chunk;
    }
    if (::fsync(out_fd.value) != 0) {
        error = "cannot sync extraction staging file";
        return false;
    }
    return true;
#else
    (void)package; (void)member; (void)destination; (void)error;
    return false;
#endif
}

bool start_filter_stream(const std::string& executable,
                         const std::vector<std::string>& args,
                         const std::filesystem::path& input,
                         unsigned timeout_ms, ChildGuard& guard, Stream& stream,
                         std::string& error) {
#ifndef _WIN32
    int out_pipe[2]{-1, -1}, err_pipe[2]{-1, -1};
    if (::pipe(out_pipe) != 0 || ::pipe(err_pipe) != 0) {
        error = "cannot create extraction pipes";
        if (out_pipe[0] >= 0) { ::close(out_pipe[0]); ::close(out_pipe[1]); }
        if (err_pipe[0] >= 0) { ::close(err_pipe[0]); ::close(err_pipe[1]); }
        return false;
    }
    std::vector<std::string> argv_text;
    argv_text.reserve(args.size() + 1);
    argv_text.push_back(executable);
    for (const auto& arg : args) argv_text.push_back(arg);
    std::vector<std::vector<char>> argv_storage;
    argv_storage.reserve(argv_text.size());
    for (const auto& arg : argv_text) {
        std::vector<char> bytes(arg.begin(), arg.end());
        bytes.push_back('\0');
        argv_storage.push_back(std::move(bytes));
    }
    std::vector<char*> argv;
    argv.reserve(argv_storage.size() + 1);
    for (auto& arg : argv_storage) argv.push_back(arg.data());
    argv.push_back(nullptr);
    char* envp[] = {const_cast<char*>("PATH=/usr/bin:/bin"),
                    const_cast<char*>("LC_ALL=C"), nullptr};
    const pid_t child = ::fork();
    if (child < 0) {
        error = "cannot start extraction helper";
        ::close(out_pipe[0]); ::close(out_pipe[1]);
        ::close(err_pipe[0]); ::close(err_pipe[1]);
        return false;
    }
    if (child == 0) {
        ::setpgid(0, 0);
        const int input_fd = ::open(input.c_str(),
                                    O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
        if (input_fd < 0) ::_exit(126);
        if (::dup2(input_fd, STDIN_FILENO) < 0 ||
            ::dup2(out_pipe[1], STDOUT_FILENO) < 0 ||
            ::dup2(err_pipe[1], STDERR_FILENO) < 0) ::_exit(126);
        ::close(input_fd);
        ::close(out_pipe[0]); ::close(out_pipe[1]);
        ::close(err_pipe[0]); ::close(err_pipe[1]);
        ::execve(executable.c_str(), argv.data(), envp);
        ::_exit(127);
    }
    ::setpgid(child, child);
    ::close(out_pipe[1]);
    ::close(err_pipe[1]);
    guard.pid = child;
    guard.active = true;
    stream.out.reset(out_pipe[0]);
    stream.err.reset(err_pipe[0]);
    stream.deadline = Clock::now() + std::chrono::milliseconds(timeout_ms);
    if (timeout_ms == 0 || timeout_ms > kExtractionTimeoutSeconds * 1000)
        stream.deadline = Clock::now() + std::chrono::seconds(kExtractionTimeoutSeconds);
    return true;
#else
    (void)executable; (void)args; (void)input; (void)timeout_ms; (void)guard; (void)stream;
    (void)error;
    return false;
#endif
}

bool normalize_deb_tar_path(std::string_view raw, std::string& out, bool& root, std::string& error) {
    out.clear();
    root = false;
    if (raw == "." || raw == "./") {
        root = true;
        return true;
    }
    std::string_view name = raw;
    if (name.rfind("./", 0) == 0) name.remove_prefix(2);
    if (name.empty() || name == ".") {
        root = true;
        return true;
    }
    while (!name.empty() && name.back() == '/') name.remove_suffix(1);
    if (name.empty()) {
        root = true;
        return true;
    }
    if (!validate_relative_member_path(name, error)) return false;
    out.assign(name);
    return true;
}

bool normalize_deb_symlink_target(const std::string& member, std::string_view linkname,
                                  std::string& out, std::string& error) {
    out.clear();
    if (linkname.empty() || linkname.size() > 4096) {
        error = "archive symlink target is empty or too long";
        return false;
    }
    if (linkname.front() == '/' || linkname.front() == '\\' ||
        linkname.find('\\') != std::string_view::npos ||
        linkname.find('\0') != std::string_view::npos ||
        linkname.find('\n') != std::string_view::npos ||
        linkname.find('\r') != std::string_view::npos) {
        error = "archive symlink target is absolute or contains invalid characters";
        return false;
    }
    std::vector<std::string> parts;
    const auto slash = member.rfind('/');
    if (slash != std::string::npos) {
        std::string_view parent = std::string_view(member).substr(0, slash);
        std::size_t start = 0;
        while (start <= parent.size()) {
            const auto next = parent.find('/', start);
            const auto part = parent.substr(start, next == std::string_view::npos ? std::string_view::npos : next - start);
            if (!part.empty()) parts.emplace_back(part);
            if (next == std::string_view::npos) break;
            start = next + 1;
        }
    }
    std::size_t start = 0;
    while (start <= linkname.size()) {
        const auto next = linkname.find('/', start);
        const auto part = linkname.substr(start, next == std::string_view::npos ? std::string_view::npos : next - start);
        if (part.empty() || part == ".") {
            // Ignore a trailing slash; reject empty components elsewhere.
            if (part.empty() && next == linkname.size() && start == linkname.size()) break;
            if (part.empty()) { error = "archive symlink target has an empty component"; return false; }
        } else if (part == "..") {
            if (parts.empty()) { error = "archive symlink target escapes the archive root"; return false; }
            parts.pop_back();
        } else {
            for (const char c : part) {
                const auto byte = static_cast<unsigned char>(c);
                if (byte < 32 || byte == 127) {
                    error = "archive symlink target contains control characters";
                    return false;
                }
            }
            parts.emplace_back(part);
        }
        if (next == std::string_view::npos) break;
        start = next + 1;
    }
    if (parts.empty()) {
        error = "archive symlink resolves to the archive root";
        return false;
    }
    for (const auto& part : parts) {
        if (!out.empty()) out.push_back('/');
        out += part;
    }
    if (!validate_relative_member_path(out, error)) return false;
    return true;
}

struct DebTarEntry {
    char type = '0';
    std::uint64_t size = 0;
};

bool parse_deb_tar_metadata(Stream& stream, std::map<std::string, DebTarEntry>& entries,
                            std::map<std::string, std::string>& symlinks,
                            std::string& error) {
    entries.clear();
    symlinks.clear();
    std::string longname, longlink;
    bool have_longname = false, have_longlink = false;
    bool have_root = false;
    std::uint64_t count = 0;
    std::uint64_t total_drained = 0;
    auto drain_blocks = [&](std::uint64_t size, std::string& err) {
        if (!stream.drain_payload(size, total_drained, err)) return false;
        const auto padding = (512 - (size % 512)) % 512;
        return padding == 0 || stream.drain_payload(padding, total_drained, err);
    };
    auto read_long = [&](std::uint64_t size, std::string& out, std::string& err) {
        if (size == 0 || size > 4096) { err = "archive long link data is outside bounds"; return false; }
        std::vector<unsigned char> data(static_cast<std::size_t>(size));
        if (!stream.read_exact(data.data(), data.size(), err)) return false;
        const auto padding = (512 - (size % 512)) % 512;
        if (padding) {
            std::array<unsigned char, 512> pad{};
            if (!stream.read_exact(pad.data(), padding, err)) return false;
        }
        return parse_gnu_longname(data, out, err);
    };
    for (;;) {
        std::array<unsigned char, 512> header{};
        if (!stream.read_exact(header.data(), header.size(), error)) {
            error += stream.stderr_text.empty() ? std::string{} : ": " + stream.stderr_text;
            return false;
        }
        bool all_zero = true;
        for (const auto byte : header) if (byte != 0) { all_zero = false; break; }
        if (all_zero) break;
        std::string raw_name;
        std::uint64_t size = 0;
        char type = '0';
        if (!parse_tar_header(header, raw_name, size, type, error)) return false;
        if (type == 'L') {
            if (have_longname || !read_long(size, longname, error)) return false;
            have_longname = true;
            continue;
        }
        if (type == 'K') {
            if (have_longlink || !read_long(size, longlink, error)) return false;
            have_longlink = true;
            continue;
        }
        if (have_longname) { raw_name = longname; have_longname = false; longname.clear(); }
        std::string member_longlink;
        if (have_longlink) {
            member_longlink = longlink;
            have_longlink = false;
            longlink.clear();
        }
        if (type != '0' && type != '5' && type != '2') {
            error = "Debian archive member type is not permitted";
            return false;
        }
        if (++count > kMaxDebEntries) {
            error = "Debian archive has too many members";
            return false;
        }
        std::string name;
        bool root = false;
        if (!normalize_deb_tar_path(raw_name, name, root, error)) return false;
        if (root) {
            if (type != '5' || have_root || size != 0) {
                error = "Debian archive has an invalid root member";
                return false;
            }
            have_root = true;
            continue;
        }
        if (entries.count(name) || symlinks.count(name)) {
            error = "Debian archive contains duplicate members";
            return false;
        }
        if (type == '5') {
            if (size != 0) { error = "Debian archive directory has a non-zero size"; return false; }
            entries.emplace(name, DebTarEntry{type, size});
            continue;
        }
        if (size > kMaxDebTarStreamBytes) {
            error = "Debian archive member exceeds the extraction bound";
            return false;
        }
        if (type == '2') {
            if (size != 0) { error = "Debian archive symlink has a non-zero size"; return false; }
            std::string raw_link = tar_field(header, 157, 100);
            if (!member_longlink.empty()) raw_link = member_longlink;
            std::string target;
            if (!normalize_deb_symlink_target(name, raw_link, target, error)) return false;
            symlinks.emplace(name, std::move(target));
            entries.emplace(name, DebTarEntry{type, size});
            continue;
        }
        entries.emplace(name, DebTarEntry{type, size});
        if (!drain_blocks(size, error)) return false;
    }
    if (have_longname || have_longlink) {
        error = "Debian archive has a dangling long name";
        return false;
    }
    return true;
}

bool resolve_deb_required_member(const std::map<std::string, DebTarEntry>& entries,
                                 const std::map<std::string, std::string>& symlinks,
                                 const std::string& requested, std::string& resolved,
                                 std::uint64_t& size, std::string& error) {
    std::string current = requested;
    std::set<std::string> seen;
    for (std::uint64_t depth = 0; depth <= kMaxDebSymlinkDepth; ++depth) {
        if (!seen.insert(current).second) {
            error = "Debian archive contains a symlink loop";
            return false;
        }
        const auto entry = entries.find(current);
        if (entry == entries.end()) {
            error = "Debian package is missing required member " + requested;
            return false;
        }
        if (entry->second.type == '0') {
            resolved = current;
            size = entry->second.size;
            return true;
        }
        if (entry->second.type != '2') {
            error = "Debian package required member is not a regular file";
            return false;
        }
        const auto link = symlinks.find(current);
        if (link == symlinks.end()) {
            error = "Debian package symlink target is missing";
            return false;
        }
        current = link->second;
    }
    error = "Debian package symlink chain exceeds the depth bound";
    return false;
}

} // namespace
#endif

bool extract_deb_package(const std::filesystem::path& package,
                         const std::filesystem::path& destination,
                         const std::string& driver_version, const std::string& architecture,
                         const std::string& xz_executable, unsigned timeout_ms,
                         std::vector<std::string>& notices, std::string& error) {
    notices.clear();
    if (!valid_driver_version(driver_version) || !valid_architecture(architecture)) {
        error = "package identity is invalid";
        return false;
    }
#ifndef _WIN32
    DebArMember data_member;
    if (!parse_deb_ar(package, data_member, error)) return false;
    std::string tool_error;
    const auto xz = find_trusted_tool(xz_executable,
        {"/usr/bin/xz", "/bin/xz", "/usr/local/bin/xz"}, "xz", tool_error);
    if (xz.empty()) { error = tool_error; return false; }
    const auto staging_data = destination / ".deb-data.tar.xz.tmp";
    struct TempCleanup {
        std::filesystem::path path;
        ~TempCleanup() { std::error_code ec; std::filesystem::remove(path, ec); }
    } temp_cleanup{staging_data};
    if (!copy_deb_member(package, data_member, staging_data, error)) return false;
    const std::vector<std::string> xz_args = {"-d", "-c", "--memlimit=64MiB", "--threads=1"};

    std::map<std::string, DebTarEntry> entries;
    std::map<std::string, std::string> symlinks;
    {
        ChildGuard guard;
        Stream stream;
        stream.max_bytes = kMaxDebTarStreamBytes;
        if (!start_filter_stream(xz, xz_args, staging_data, timeout_ms, guard, stream, error)) {
            if (error.empty()) error = "cannot start Debian archive decompression";
            return false;
        }
        const bool parsed = parse_deb_tar_metadata(stream, entries, symlinks, error);
        int status = 0;
        if (guard.active && guard.wait_exit(status, 1000)) {
            if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
                guard.stop();
                if (parsed && error.empty()) error = "Debian archive decompressor failed";
                return false;
            }
        } else if (guard.active) {
            guard.stop();
            if (parsed) error = "Debian archive decompressor did not exit";
            return false;
        }
        if (!parsed) return false;
    }

    const std::string library_member = architecture == "x86_64"
        ? "usr/lib/x86_64-linux-gnu/libnvidia-api.so.1"
        : "usr/lib/aarch64-linux-gnu/libnvidia-api.so.1";
    const std::string copyright_member = "usr/share/doc/libnvidia-api1/copyright";
    std::string library_source, copyright_source;
    std::uint64_t library_size = 0, copyright_size = 0;
    if (!resolve_deb_required_member(entries, symlinks, library_member, library_source,
                                      library_size, error)) return false;
    if (!resolve_deb_required_member(entries, symlinks, copyright_member, copyright_source,
                                      copyright_size, error)) return false;
    if (library_source == copyright_source) {
        error = "Debian package library and license resolve to the same member";
        return false;
    }
    if (library_size == 0 || library_size > kMaxLibraryBytes) {
        error = "Debian package thermal library size is outside bounds";
        return false;
    }
    if (copyright_size == 0 || copyright_size > kMaxNoticeBytes) {
        error = "Debian package license notice size is outside bounds";
        return false;
    }

    bool have_library = false, have_copyright = false;
    {
        ChildGuard guard;
        Stream stream;
        stream.max_bytes = kMaxDebTarStreamBytes;
        if (!start_filter_stream(xz, xz_args, staging_data, timeout_ms, guard, stream, error)) {
            if (error.empty()) error = "cannot start Debian archive decompression";
            return false;
        }
        std::string longname, longlink;
        bool have_longname = false, have_longlink = false;
        std::uint64_t drained = 0;
        auto discard_blocks = [&](std::uint64_t size, std::string& err) {
            if (!stream.drain_payload(size, drained, err)) return false;
            const auto padding = (512 - (size % 512)) % 512;
            return padding == 0 || stream.drain_payload(padding, drained, err);
        };
        auto read_long = [&](std::uint64_t size, std::string& out, std::string& err) {
            if (size == 0 || size > 4096) { err = "archive long link data is outside bounds"; return false; }
            std::vector<unsigned char> data(static_cast<std::size_t>(size));
            if (!stream.read_exact(data.data(), data.size(), err)) return false;
            const auto padding = (512 - (size % 512)) % 512;
            if (padding) {
                std::array<unsigned char, 512> pad{};
                if (!stream.read_exact(pad.data(), padding, err)) return false;
            }
            return parse_gnu_longname(data, out, err);
        };
        for (;;) {
            std::array<unsigned char, 512> header{};
            if (!stream.read_exact(header.data(), header.size(), error)) break;
            bool all_zero = true;
            for (const auto byte : header) if (byte != 0) { all_zero = false; break; }
            if (all_zero) break;
            std::string raw_name;
            std::uint64_t size = 0;
            char type = '0';
            if (!parse_tar_header(header, raw_name, size, type, error)) break;
            if (type == 'L') {
                if (have_longname || !read_long(size, longname, error)) break;
                have_longname = true;
                continue;
            }
            if (type == 'K') {
                if (have_longlink || !read_long(size, longlink, error)) break;
                have_longlink = true;
                continue;
            }
            if (have_longname) { raw_name = longname; have_longname = false; longname.clear(); }
            if (have_longlink) { have_longlink = false; longlink.clear(); }
            std::string name;
            bool root = false;
            if (!normalize_deb_tar_path(raw_name, name, root, error)) break;
            if (root) continue;
            if (type == '0' && (name == library_source || name == copyright_source)) {
                const bool is_library = name == library_source;
                if (size != (is_library ? library_size : copyright_size)) {
                    error = "Debian archive member size changed between validation passes";
                    break;
                }
                if ((is_library && have_library) || (!is_library && have_copyright)) break;
                const auto target = destination / (is_library ? kPackageTarget : kDebCopyrightTarget);
                const int out = ::open(target.c_str(),
                                       O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
                if (out < 0) {
                    error = std::string("cannot create extracted file: ") + std::strerror(errno);
                    break;
                }
                Fd out_fd(out);
                std::uint64_t remaining = size;
                std::array<unsigned char, 65536> buffer{};
                bool ok = true;
                while (remaining > 0) {
                    const auto chunk = static_cast<std::size_t>(std::min<std::uint64_t>(remaining, buffer.size()));
                    if (!stream.read_exact(buffer.data(), chunk, error) ||
                        !write_fd_all(out_fd.value, buffer.data(), chunk, error)) {
                        ok = false;
                        break;
                    }
                    remaining -= chunk;
                }
                if (ok) {
                    const auto padding = (512 - (size % 512)) % 512;
                    if (padding) {
                        std::array<unsigned char, 512> pad{};
                        if (!stream.read_exact(pad.data(), padding, error)) ok = false;
                    }
                }
                if (!ok || ::fsync(out_fd.value) != 0) {
                    if (ok) error = "cannot sync extracted file";
                    ::unlink(target.c_str());
                    break;
                }
                if (is_library) have_library = true;
                else have_copyright = true;
                continue;
            }
            if (!discard_blocks(size, error)) break;
        }
        int status = 0;
        if (guard.active && guard.wait_exit(status, 1000)) {
            if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
                guard.stop();
                if (error.empty()) error = "Debian archive decompressor failed";
            }
        } else if (guard.active) {
            guard.stop();
            if (error.empty()) error = "Debian archive decompressor did not exit";
        }
    }
    auto cleanup_partial = [&]() {
        if (have_library || have_copyright) {
            std::error_code remove_ec;
            std::filesystem::remove(destination / kPackageTarget, remove_ec);
            std::filesystem::remove(destination / kDebCopyrightTarget, remove_ec);
        }
    };
    if (!error.empty()) {
        cleanup_partial();
        return false;
    }
    if (!have_library || !have_copyright) {
        error = "Debian package is missing the thermal library or copyright notice";
        cleanup_partial();
        return false;
    }
    if (!validate_elf_library(destination / kPackageTarget, architecture, driver_version, error)) {
        cleanup_partial();
        return false;
    }
    notices.push_back(kDebCopyrightTarget);
    return true;
#else
    (void)package; (void)destination; (void)driver_version; (void)architecture;
    (void)xz_executable; (void)timeout_ms; (void)notices; (void)error;
    error = "Debian package extraction is supported on Linux only";
    return false;
#endif
}

} // namespace detail

#ifndef _WIN32
namespace {

std::string sha256_bytes(std::string_view data) {
    tst::crypto::Sha256 hash;
    hash.update(data);
    return hash.finish_hex();
}

struct TempDirectoryGuard {
    std::filesystem::path path;
    bool keep = false;
    ~TempDirectoryGuard() {
        if (keep || path.empty()) return;
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
};

bool create_private_temp_directory(TempDirectoryGuard& guard, std::string& error) {
    std::error_code ec;
    const auto base = std::filesystem::temp_directory_path(ec);
    if (ec || base.empty()) {
        error = "temporary directory is unavailable";
        return false;
    }
    if (!validate_ancestors(base, true, error)) return false;
    std::string pattern = (base / "tst-aurel-XXXXXX").string();
    std::vector<char> chars(pattern.begin(), pattern.end());
    chars.push_back('\0');
    const char* created = ::mkdtemp(chars.data());
    if (!created) {
        error = std::string("cannot create private temporary directory: ") + std::strerror(errno);
        return false;
    }
    guard.path.assign(created);
    if (::chmod(guard.path.c_str(), 0700) != 0 ||
        !trusted_directory(guard.path, true, error)) {
        std::error_code remove_ec;
        std::filesystem::remove_all(guard.path, remove_ec);
        guard.path.clear();
        if (error.empty()) error = "private temporary directory is untrusted";
        return false;
    }
    return true;
}

struct RepositoryTarget {
    std::string family;
    std::string repo_arch;
    std::string package_arch;
    std::string identity;
    std::string base_url;
    std::string expected_signing_fingerprint;
};

std::vector<RepositoryTarget> repository_targets(const std::string& architecture) {
    std::vector<RepositoryTarget> targets;
    if (architecture == "x86_64") {
        targets.push_back({"debian13", "x86_64", "amd64", "debian13/x86_64",
                           "https://developer.download.nvidia.com/compute/cuda/repos/debian13/x86_64",
                           kPinnedFingerprintDebian13});
        targets.push_back({"debian12", "x86_64", "amd64", "debian12/x86_64",
                           "https://developer.download.nvidia.com/compute/cuda/repos/debian12/x86_64",
                           kPinnedFingerprintLegacy});
    } else if (architecture == "aarch64") {
        targets.push_back({"debian13", "sbsa", "arm64", "debian13/sbsa",
                           "https://developer.download.nvidia.com/compute/cuda/repos/debian13/sbsa",
                           kPinnedFingerprintDebian13});
        targets.push_back({"debian12", "sbsa", "arm64", "debian12/sbsa",
                           "https://developer.download.nvidia.com/compute/cuda/repos/debian12/sbsa",
                           kPinnedFingerprintLegacy});
    }
    return targets;
}

std::vector<std::string> allowed_fingerprints_for(const RepositoryTarget& target,
                                                  const ResolverOptions& options) {
    // Production binds each repository family to NVIDIA's observed signing
    // identity (Debian 13 rotated key vs Debian 12 legacy key). Tests may
    // override the identity set; production callers leave it empty.
    if (!options.trusted_key_fingerprints.empty()) return options.trusted_key_fingerprints;
    return {target.expected_signing_fingerprint};
}

bool cache_read_file(const std::filesystem::path& path, std::uint64_t max_bytes,
                     std::string& contents, bool& present, bool& rejected,
                     std::string& error, NetworkAccounting* accounting = nullptr) {
    present = false;
    rejected = false;
    error.clear();
    std::error_code ec;
    const auto status = std::filesystem::symlink_status(path, ec);
    if (ec) {
        if (ec.value() == static_cast<int>(ENOENT)) return true;
        rejected = true;
        error = "cannot inspect cached metadata";
        return true;
    }
    if (!std::filesystem::exists(status)) return true;
    std::string read_error;
    if (!read_user_file(path, max_bytes, contents, read_error)) {
        rejected = true;
        error = read_error;
        return true;
    }
    present = true;
    if (accounting) accounting->cache_read_bytes += contents.size();
    return true;
}

bool read_cache_metadata_date(const std::filesystem::path& repo_cache_dir,
                              std::int64_t& date_epoch, bool& present, bool& rejected,
                              NetworkAccounting* accounting) {
    date_epoch = 0;
    present = false;
    rejected = false;
    std::string text, error;
    if (!cache_read_file(repo_cache_dir / "Metadata-Date", 64, text, present, rejected,
                         error, accounting)) {
        rejected = true;
        return false;
    }
    if (!present) return true;
    auto value = trim(text);
    while (!value.empty() && (value.back() == '\n' || value.back() == '\r')) value.pop_back();
    std::uint64_t parsed = 0;
    if (!parse_decimal_u64(value, parsed) || parsed > static_cast<std::uint64_t>(
            std::numeric_limits<std::int64_t>::max())) {
        present = false;
        rejected = true;
        return false;
    }
    date_epoch = static_cast<std::int64_t>(parsed);
    return true;
}

struct CacheUpdateLock {
    int fd = -1;
    ~CacheUpdateLock() { if (fd >= 0) ::close(fd); }
    bool acquire(const std::filesystem::path& dir, std::string& error, unsigned timeout_seconds = 5) {
        if (!ensure_private_directory(dir, error)) return false;
        const auto lock_path = dir / ".lock";
        fd = ::open(lock_path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
        if (fd < 0) {
            error = std::string("cannot open cache lock: ") + std::strerror(errno);
            return false;
        }
        struct stat st {};
        if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) ||
            st.st_uid != ::geteuid() || (st.st_mode & (S_IWGRP | S_IWOTH)) != 0) {
            error = "cache lock file is untrusted";
            return false;
        }
        const auto deadline = Clock::now() + std::chrono::seconds(timeout_seconds);
        for (;;) {
            if (::flock(fd, LOCK_EX | LOCK_NB) == 0) return true;
            if (errno != EWOULDBLOCK && errno != EAGAIN) {
                error = std::string("cannot lock cache update: ") + std::strerror(errno);
                return false;
            }
            if (Clock::now() >= deadline) {
                error = "cache update lock timed out";
                return false;
            }
            ::usleep(20000);
        }
    }
};

bool update_inrelease_cache(const std::filesystem::path& repo_cache_dir,
                            const std::string& signed_text,
                            const detail::InReleaseMetadata& metadata,
                            const ResolverOptions& options,
                            NetworkAccounting& accounting, bool& cache_rejected,
                            std::string& reason, std::string& detail) {
    if (repo_cache_dir.empty()) return true;
    CacheUpdateLock lock;
    std::string lock_error;
    if (!lock.acquire(repo_cache_dir, lock_error)) {
        cache_rejected = true;
        return true;
    }
    if (options.test_cache_update_hook) options.test_cache_update_hook("inrelease");
    std::int64_t existing_date = 0;
    bool state_present = false, state_rejected = false;
    (void)read_cache_metadata_date(repo_cache_dir, existing_date, state_present,
                                   state_rejected, &accounting);
    if (state_rejected) cache_rejected = true;
    if (state_present && existing_date > metadata.date_epoch) {
        reason = "repository_metadata_rollback";
        detail = "refusing to overwrite newer cached signed metadata with an older response";
        return false;
    }
    std::string write_error;
    if (!write_private_file(repo_cache_dir / "InRelease", signed_text, write_error)) {
        cache_rejected = true;
        return true;
    }
    accounting.cache_write_bytes += signed_text.size();
    const auto next_date = state_present ? std::max(existing_date, metadata.date_epoch)
                                         : metadata.date_epoch;
    const auto state_text = std::to_string(next_date) + "\n";
    if (!write_private_file(repo_cache_dir / "Metadata-Date", state_text, write_error)) {
        cache_rejected = true;
        return true;
    }
    accounting.cache_write_bytes += state_text.size();
    return true;
}

std::string map_repository_fetch_reason(const std::string& fetch_reason) {
    if (network_configuration_failure(fetch_reason) ||
        fetch_reason == "download_helper_unavailable" ||
        fetch_reason == "download_redirect_rejected" ||
        fetch_reason == "download_limit_exceeded" ||
        fetch_reason == "download_headers_exceeded" ||
        fetch_reason == "download_content_length_mismatch" ||
        fetch_reason == "download_url_invalid" ||
        fetch_reason == "download_limit_invalid") {
        return fetch_reason;
    }
    return "repository_download_failed";
}

std::string cache_key_for_target(const RepositoryTarget& target) {
    return target.family + "-" + target.repo_arch;
}

bool check_metadata_freshness(const detail::InReleaseMetadata& metadata,
                              std::int64_t rollback_baseline,
                              std::string& reason, std::string& detail) {
    const auto now_time = std::time(nullptr);
    if (now_time <= 0) {
        reason = "repository_metadata_invalid";
        detail = "system clock is unavailable";
        return false;
    }
    const auto now = static_cast<std::int64_t>(now_time);
    if (metadata.has_valid_until && now > metadata.valid_until_epoch) {
        reason = "repository_metadata_expired";
        detail = "signed repository metadata has passed its Valid-Until expiry";
        return false;
    }
    if (metadata.date_epoch > now + static_cast<std::int64_t>(kMaxRepositoryFutureSkewSeconds)) {
        reason = "repository_metadata_freshness_invalid";
        detail = "repository metadata timestamp is in the future";
        return false;
    }
    if (rollback_baseline > 0 && metadata.date_epoch < rollback_baseline) {
        reason = "repository_metadata_rollback";
        detail = "repository metadata timestamp rolled back behind the cached signed metadata";
        return false;
    }
    if (now > metadata.date_epoch + static_cast<std::int64_t>(kMaxRepositoryMetadataAgeSeconds)) {
        reason = "repository_metadata_stale";
        detail = "repository metadata is older than the freshness bound";
        return false;
    }
    return true;
}

bool update_packages_cache(const std::filesystem::path& repo_cache_dir,
                           const std::string& packages_compressed,
                           std::int64_t metadata_date_epoch,
                           const ResolverOptions& options,
                           NetworkAccounting& accounting, bool& cache_rejected) {
    if (repo_cache_dir.empty()) return true;
    CacheUpdateLock lock;
    std::string lock_error;
    if (!lock.acquire(repo_cache_dir, lock_error)) {
        cache_rejected = true;
        return true;
    }
    if (options.test_cache_update_hook) options.test_cache_update_hook("packages");
    std::int64_t state_date = 0;
    bool state_present = false, state_rejected = false;
    (void)read_cache_metadata_date(repo_cache_dir, state_date, state_present,
                                   state_rejected, &accounting);
    if (state_rejected) cache_rejected = true;
    if (state_present && state_date > metadata_date_epoch) {
        // A concurrent writer stored newer authenticated metadata; do not
        // replace its index with bytes from older metadata.
        return true;
    }
    std::string write_error;
    if (!write_private_file(repo_cache_dir / "Packages.gz", packages_compressed, write_error)) {
        cache_rejected = true;
        return true;
    }
    accounting.cache_write_bytes += packages_compressed.size();
    return true;
}

bool resolve_repository(const RepositoryTarget& target, const std::string& driver_version,
                        const ResolverOptions& options, const std::filesystem::path& temp_dir,
                        const std::filesystem::path& keyring_path,
                        const std::string& gpgv_path, const std::string& gzip_path,
                        NetworkAccounting& accounting, PackageResolution& resolution,
                        std::string& reason, std::string& detail) {
    reason.clear();
    detail.clear();
    const auto fingerprints = allowed_fingerprints_for(target, options);
    const auto cache_root = options.cache_directory.empty()
        ? cache_home_path() : options.cache_directory;
    const bool cache_enabled = options.use_cache && !cache_root.empty();
    const auto repo_cache_dir = cache_enabled
        ? cache_root / "repos" / target.family / target.repo_arch
        : std::filesystem::path{};
    const auto key = cache_key_for_target(target);
    bool inrelease_cache_hit = false;
    bool packages_cache_hit = false;
    bool cache_rejected = false;
    std::int64_t rollback_baseline = 0;

    detail::InReleaseMetadata inrelease;
    std::string inrelease_plain;
    std::uint64_t inrelease_signed_size = 0;
    std::string signing_fingerprint, signing_uid;
    bool have_inrelease = false;

    if (cache_enabled) {
        std::int64_t state_date = 0;
        bool state_present = false, state_rejected = false;
        (void)read_cache_metadata_date(repo_cache_dir, state_date, state_present,
                                       state_rejected, &accounting);
        if (state_rejected) cache_rejected = true;
        if (state_present) rollback_baseline = state_date;

        const auto cached_path = repo_cache_dir / "InRelease";
        std::string cached_text, cache_error;
        bool present = false, rejected = false;
        (void)cache_read_file(cached_path, kMaxInReleaseBytes, cached_text, present,
                              rejected, cache_error, &accounting);
        if (rejected) cache_rejected = true;
        if (present) {
            const auto cached_input = temp_dir / (key + "-cached-InRelease");
            const auto cached_verified = temp_dir / (key + "-cached-InRelease.verified");
            std::string write_error;
            if (write_new_file(cached_input, cached_text, 0600, write_error)) {
                std::string cached_fingerprint, cached_uid, signature_error;
                if (detail::verify_repository_signature(gpgv_path, keyring_path, cached_input,
                        cached_verified, fingerprints, options.metadata_timeout_seconds * 1000,
                        cached_fingerprint, cached_uid, signature_error)) {
                    std::string verified_text, read_error;
                    if (read_bounded_file(cached_verified, kMaxInReleaseBytes, verified_text, read_error)) {
                        detail::InReleaseMetadata cached_metadata;
                        std::string parse_error;
                        if (detail::parse_repository_inrelease(verified_text, target.repo_arch,
                                cached_metadata, parse_error)) {
                            if (state_present && state_date > cached_metadata.date_epoch) {
                                cache_rejected = true;
                            } else {
                                std::string fresh_reason, fresh_detail;
                                if (check_metadata_freshness(cached_metadata, 0, fresh_reason, fresh_detail)) {
                                    inrelease = cached_metadata;
                                    inrelease_plain = verified_text;
                                    inrelease_signed_size = cached_text.size();
                                    signing_fingerprint = cached_fingerprint;
                                    signing_uid = cached_uid;
                                    inrelease_cache_hit = true;
                                    have_inrelease = true;
                                } else {
                                    rollback_baseline = std::max(rollback_baseline,
                                        cached_metadata.date_epoch);
                                    if (fresh_reason == "repository_metadata_freshness_invalid")
                                        cache_rejected = true;
                                }
                            }
                        } else {
                            cache_rejected = true;
                        }
                    } else {
                        cache_rejected = true;
                    }
                } else {
                    cache_rejected = true;
                }
            } else {
                cache_rejected = true;
            }
        }
    }

    if (!have_inrelease) {
        const auto fetched_path = temp_dir / (key + "-InRelease");
        const auto verified_path = temp_dir / (key + "-InRelease.verified");
        FetchRequest fetch;
        fetch.url = target.base_url + "/InRelease";
        fetch.output = fetched_path;
        fetch.max_bytes = kMaxInReleaseBytes;
        fetch.max_header_bytes = options.max_http_header_bytes;
        fetch.timeout_seconds = options.metadata_timeout_seconds;
        fetch.kind = FetchKind::metadata;
        FetchResponse response;
        std::string fetch_reason, fetch_detail;
        const bool fetch_ok = fetch_url(options, fetch, response, fetch_reason, fetch_detail);
        record_fetch_accounting(accounting, FetchKind::metadata, response, fetch_ok);
        if (!fetch_ok) {
            reason = map_repository_fetch_reason(fetch_reason);
            detail = target.identity + ": " + fetch_detail;
            return false;
        }
        std::string signed_text, read_error;
        if (!read_bounded_file(fetched_path, kMaxInReleaseBytes, signed_text, read_error)) {
            mark_response_failed_accounting(accounting, response);
            reason = "repository_download_failed";
            detail = target.identity + ": downloaded repository metadata is unavailable";
            return false;
        }
        std::string signature_error;
        if (!detail::verify_repository_signature(gpgv_path, keyring_path, fetched_path,
                verified_path, fingerprints, options.metadata_timeout_seconds * 1000,
                signing_fingerprint, signing_uid, signature_error)) {
            mark_response_failed_accounting(accounting, response);
            reason = "repository_signature_invalid";
            detail = target.identity + ": " + signature_error;
            return false;
        }
        std::string verified_text;
        if (!read_bounded_file(verified_path, kMaxInReleaseBytes, verified_text, read_error)) {
            mark_response_failed_accounting(accounting, response);
            reason = "repository_metadata_invalid";
            detail = target.identity + ": verified repository metadata is unavailable";
            return false;
        }
        std::string parse_error;
        if (!detail::parse_repository_inrelease(verified_text, target.repo_arch, inrelease, parse_error)) {
            mark_response_failed_accounting(accounting, response);
            reason = "repository_metadata_invalid";
            detail = target.identity + ": " + parse_error;
            return false;
        }
        if (!check_metadata_freshness(inrelease, rollback_baseline, reason, detail)) {
            mark_response_failed_accounting(accounting, response);
            detail = target.identity + ": " + detail;
            return false;
        }
        inrelease_plain = verified_text;
        inrelease_signed_size = signed_text.size();
        have_inrelease = true;
        if (cache_enabled) {
            if (!update_inrelease_cache(repo_cache_dir, signed_text, inrelease, options,
                                        accounting, cache_rejected, reason, detail)) {
                detail = target.identity + ": " + detail;
                return false;
            }
        }
    }

    detail::InReleaseMetadata::HashEntry packages_entry;
    bool found_packages_entry = false;
    for (const auto& entry : inrelease.sha256_entries) {
        if (entry.filename == "Packages.gz") {
            if (found_packages_entry) {
                reason = "repository_metadata_invalid";
                detail = target.identity + ": duplicate Packages.gz metadata entry";
                return false;
            }
            packages_entry = entry;
            found_packages_entry = true;
        }
    }
    if (!found_packages_entry || packages_entry.size == 0 ||
        packages_entry.size > kMaxPackagesCompressedBytes) {
        reason = "repository_metadata_invalid";
        detail = target.identity + ": signed metadata lacks a bounded Packages.gz entry";
        return false;
    }

    std::string packages_compressed;
    bool have_packages = false;
    if (cache_enabled) {
        const auto cached_path = repo_cache_dir / "Packages.gz";
        std::string cached_text, cache_error;
        bool present = false, rejected = false;
        (void)cache_read_file(cached_path, packages_entry.size, cached_text, present,
                              rejected, cache_error, &accounting);
        if (rejected) cache_rejected = true;
        if (present) {
            if (cached_text.size() == packages_entry.size &&
                sha256_bytes(cached_text) == packages_entry.sha256) {
                packages_compressed = std::move(cached_text);
                packages_cache_hit = true;
                have_packages = true;
            } else {
                cache_rejected = true;
            }
        }
    }
    if (!have_packages) {
        const auto fetched_path = temp_dir / (key + "-Packages.gz");
        FetchRequest fetch;
        fetch.url = target.base_url + "/Packages.gz";
        fetch.output = fetched_path;
        fetch.max_bytes = packages_entry.size;
        fetch.max_header_bytes = options.max_http_header_bytes;
        fetch.timeout_seconds = options.metadata_timeout_seconds;
        fetch.kind = FetchKind::metadata;
        FetchResponse response;
        std::string fetch_reason, fetch_detail;
        const bool fetch_ok = fetch_url(options, fetch, response, fetch_reason, fetch_detail);
        record_fetch_accounting(accounting, FetchKind::metadata, response, fetch_ok);
        if (!fetch_ok) {
            reason = map_repository_fetch_reason(fetch_reason);
            detail = target.identity + ": " + fetch_detail;
            return false;
        }
        if (!read_bounded_file(fetched_path, packages_entry.size, packages_compressed, fetch_detail)) {
            mark_response_failed_accounting(accounting, response);
            reason = "repository_download_failed";
            detail = target.identity + ": downloaded package index is unavailable";
            return false;
        }
        if (packages_compressed.size() != packages_entry.size ||
            sha256_bytes(packages_compressed) != packages_entry.sha256) {
            mark_response_failed_accounting(accounting, response);
            reason = "repository_packages_invalid";
            detail = target.identity + ": Packages.gz does not match the authenticated InRelease hash";
            return false;
        }
        if (cache_enabled) {
            (void)update_packages_cache(repo_cache_dir, packages_compressed,
                                        inrelease.date_epoch, options, accounting, cache_rejected);
        }
    }

    const auto packages_input = temp_dir / (key + "-Packages.gz.verified");
    std::string write_error;
    if (!write_new_file(packages_input, packages_compressed, 0600, write_error)) {
        reason = "repository_metadata_invalid";
        detail = target.identity + ": cannot stage authenticated package index";
        return false;
    }
    std::string packages_index, decompress_error;
    if (!decompress_file_to_string(gzip_path, {"-d", "-c"}, packages_input,
                                   static_cast<std::size_t>(kMaxPackagesIndexBytes),
                                   options.metadata_timeout_seconds * 1000,
                                   packages_index, decompress_error)) {
        reason = "repository_metadata_invalid";
        detail = target.identity + ": " + decompress_error;
        return false;
    }
    detail::PackageMatch match;
    if (!detail::parse_packages_index(packages_index, target.package_arch, driver_version,
                                      match, detail, reason)) {
        if (!reason.empty() && detail.find(target.identity) == std::string::npos)
            detail = target.identity + ": " + detail;
        return false;
    }
    if (match.size > options.max_deb_package_bytes) {
        reason = "package_size_exceeds_limit";
        detail = target.identity + ": matching package exceeds the configured size bound";
        return false;
    }
    resolution.available = true;
    resolution.state = "available";
    resolution.reason = "official_standalone_package_available";
    resolution.detail = "exact driver-version match from authenticated NVIDIA repository metadata";
    resolution.architecture = target.package_arch == "amd64" ? "x86_64" : "aarch64";
    resolution.driver_version = driver_version;
    resolution.repository_identity = target.identity;
    resolution.repository_url = target.base_url;
    resolution.repository_origin = inrelease.origin;
    resolution.repository_label = inrelease.label;
    resolution.signing_key_fingerprint = signing_fingerprint;
    resolution.signing_key_uid = signing_uid;
    resolution.package_filename = match.filename;
    resolution.package_version = match.version;
    resolution.package_revision = match.revision;
    resolution.package_url = target.base_url + "/" + match.filename;
    resolution.package_sha256 = match.sha256;
    resolution.package_bytes = match.size;
    resolution.repository_metadata_bytes = inrelease_signed_size + packages_entry.size;
    resolution.metadata_network_bytes = accounting.metadata_body_bytes;
    resolution.total_network_bytes = accounting.body_bytes;
    resolution.network = accounting;
    std::string cache_state;
    if (inrelease_cache_hit && packages_cache_hit) cache_state = "metadata_cache_hit";
    else if (inrelease_cache_hit) cache_state = "metadata_partial_cache_hit";
    else cache_state = "metadata_download";
    if (packages_cache_hit && !inrelease_cache_hit) cache_state += "+packages_cache_hit";
    if (cache_rejected) cache_state += "+cache_rejected";
    resolution.cache_utilization = cache_state;
    return true;
}

} // namespace
#endif

PackageResolution resolve_standalone_package(
    const Context& context, const std::filesystem::path& data_directory,
    const ResolverOptions& options, const std::function<void(std::string_view)>& progress) {
    (void)data_directory;
    PackageResolution result;
    result.architecture = context.architecture.empty() ? host_architecture() : context.architecture;
    result.driver_version = context.driver_version;
    auto say = [&](std::string_view message) { if (progress) progress(message); };
#ifdef _WIN32
    result.state = "unavailable";
    result.reason = "windows_uses_system_nvapi";
    result.detail = "Windows uses trusted System32 nvapi64.dll; no NVIDIA package is resolved";
    return result;
#else
    if (!context.linux_supported) {
        result.state = "unavailable";
        result.reason = "unsupported_platform";
        result.detail = "lightweight package resolution is supported on Linux only";
        return result;
    }
    if (context.driver_stack == "wsl2") {
        result.state = "unavailable";
        result.reason = "unsupported_wsl2";
        result.detail = "WSL2 uses the Windows WDDM driver; native Linux NVAPI packages are not applicable";
        return result;
    }
    if (context.driver_stack == "community_nvdriver") {
        result.state = "unavailable";
        result.reason = "unsupported_community_driver";
        result.detail = "community NVIDIA drivers expose no genuine advanced thermal channels";
        return result;
    }
    if (!valid_driver_version(result.driver_version) ||
        !valid_architecture(result.architecture)) {
        result.state = "unavailable";
        result.reason = "driver_identity_unavailable";
        result.detail = "an installed official NVIDIA driver and supported architecture are required";
        return result;
    }
    const auto targets = repository_targets(result.architecture);
    if (targets.empty()) {
        result.state = "unavailable";
        result.reason = "unsupported_architecture";
        result.detail = "no official NVIDIA repository mapping exists for this architecture";
        return result;
    }
    say("Resolving official package");
    TempDirectoryGuard temp;
    std::string temp_error;
    if (!create_private_temp_directory(temp, temp_error)) {
        result.state = "unavailable";
        result.reason = "temporary_directory_failed";
        result.detail = temp_error;
        return result;
    }
    std::string tool_error;
    const auto gpgv = find_trusted_tool(options.gpgv_executable,
        {"/usr/bin/gpgv", "/bin/gpgv", "/usr/local/bin/gpgv"}, "gpgv", tool_error);
    if (gpgv.empty()) {
        result.state = "unavailable";
        result.reason = "verification_helper_unavailable";
        result.detail = tool_error + "; install gpgv or use a verified offline package";
        return result;
    }
    const auto gzip = find_trusted_tool(options.gzip_executable,
        {"/usr/bin/gzip", "/bin/gzip", "/usr/local/bin/gzip"}, "gzip", tool_error);
    if (gzip.empty()) {
        result.state = "unavailable";
        result.reason = "verification_helper_unavailable";
        result.detail = tool_error + "; install gzip or use a verified offline package";
        return result;
    }
    const auto keyring_data = options.trusted_keyring.empty()
        ? std::vector<unsigned char>(kPinnedNvidiaKeyring.begin(), kPinnedNvidiaKeyring.end())
        : options.trusted_keyring;
    const auto keyring_path = temp.path / "nvidia-keyring.gpg";
    std::string keyring_error;
    if (!write_new_file(keyring_path,
                        std::string_view(reinterpret_cast<const char*>(keyring_data.data()),
                                         keyring_data.size()),
                        0600, keyring_error)) {
        result.state = "unavailable";
        result.reason = "temporary_directory_failed";
        result.detail = "cannot stage pinned NVIDIA keyring";
        return result;
    }
    std::string first_error_reason, first_error_detail;
    bool authenticated_without_package = false;
    std::vector<std::string> notes;
    NetworkAccounting accounting;
    for (const auto& target : targets) {
        say("Authenticating repository");
        PackageResolution candidate;
        std::string reason, detail;
        if (resolve_repository(target, result.driver_version, options, temp.path,
                               keyring_path, gpgv, gzip, accounting,
                               candidate, reason, detail)) {
            candidate.notes = std::move(notes);
            return candidate;
        }
        if (reason == "package_version_unavailable") {
            authenticated_without_package = true;
        } else if (first_error_reason.empty() || first_error_reason == "package_version_unavailable") {
            first_error_reason = reason;
            first_error_detail = detail;
        }
        if (!detail.empty()) notes.push_back(target.identity + ": " + reason + ": " + detail);
    }
    result.state = "unavailable";
    if (authenticated_without_package && first_error_reason.empty()) {
        result.reason = "package_version_unavailable";
        result.detail = "no authenticated NVIDIA repository currently publishes libnvidia-api1 " +
            result.architecture + " for exact driver version " + result.driver_version;
    } else if (!first_error_reason.empty()) {
        result.reason = first_error_reason;
        result.detail = first_error_detail;
    } else {
        result.reason = "lightweight_package_unavailable";
        result.detail = "no official standalone NVIDIA NVAPI package could be resolved";
    }
    result.network = accounting;
    result.metadata_network_bytes = accounting.metadata_body_bytes;
    result.total_network_bytes = accounting.body_bytes;
    if (!notes.empty()) result.notes = std::move(notes);
    return result;
#endif
}

std::uint64_t probe_run_package_size(const Context& context, const ResolverOptions& options,
                                     std::string* error_out, NetworkAccounting* accounting,
                                     std::string* failure_reason) {
    if (failure_reason) failure_reason->clear();
    std::uint64_t size = 0;
    auto fail = [&](std::string error) {
        if (error_out) *error_out = std::move(error);
        return std::uint64_t{0};
    };
#ifdef _WIN32
    (void)context; (void)options; (void)accounting;
    return fail("Windows uses trusted System32 nvapi64.dll; no .run archive is used");
#else
    NetworkAccounting local;
    NetworkAccounting& acc = accounting ? *accounting : local;
    const auto arch = context.architecture.empty() ? host_architecture() : context.architecture;
    if (!valid_architecture(arch) || !valid_driver_version(context.driver_version))
        return fail("driver identity is unavailable");
    const auto url = official_package_url(context.driver_version, arch);
    if (url.empty()) return fail("no official NVIDIA archive mapping for this architecture");
    TempDirectoryGuard temp;
    std::string temp_error;
    if (!create_private_temp_directory(temp, temp_error)) return fail(temp_error);
    FetchRequest fetch;
    fetch.url = url;
    fetch.output = temp.path / "headers.txt";
    fetch.head = true;
    fetch.max_header_bytes = options.max_http_header_bytes;
    fetch.timeout_seconds = 20;
    fetch.kind = FetchKind::size_probe;
    FetchResponse response;
    std::string reason, detail;
    const bool ok = fetch_url(options, fetch, response, reason, detail);
    record_fetch_accounting(acc, FetchKind::size_probe, response, ok);
    if (!ok) {
        if (failure_reason) *failure_reason = reason;
        return fail(detail.empty() ? reason : detail);
    }
    if (response.content_length > kMaxPackageBytes)
        return fail("official .run archive size exceeds the supported bound");
    size = response.content_length;
    if (size == 0) return fail("official .run archive size is not reported");
    return size;
#endif
}


#ifndef _WIN32
namespace {

bool detect_package_format(const std::filesystem::path& path, std::string& format,
                           std::string& error) {
#ifndef _WIN32
    if (!detail::validate_package_file(path, error)) return false;
    Fd fd;
    struct stat st {};
    if (!open_secure_regular(path, fd, st, error, false)) return false;
    std::array<unsigned char, 8> prefix{};
    std::size_t filled = 0;
    while (filled < prefix.size()) {
        const auto n = ::read(fd.value, prefix.data() + filled, prefix.size() - filled);
        if (n > 0) { filled += static_cast<std::size_t>(n); continue; }
        if (n < 0 && errno == EINTR) continue;
        error = n == 0 ? "package archive is truncated" : "package archive read failed";
        return false;
    }
    constexpr std::array<unsigned char, 8> ar_magic{{'!', '<', 'a', 'r', 'c', 'h', '>', '\n'}};
    if (prefix == ar_magic) {
        format = "deb";
        return true;
    }
    if (prefix[0] == '#' && prefix[1] == '!') {
        format = "run";
        return true;
    }
    error = "package format is not a supported NVIDIA .run or Debian .deb archive";
    return false;
#else
    (void)path; (void)format;
    error = "advanced thermal installer extraction is supported on Linux only";
    return false;
#endif
}


bool capture_package_identity(const std::filesystem::path& path, struct stat& st,
                              std::string& error) {
    if (::lstat(path.c_str(), &st) != 0) {
        error = std::string("cannot inspect package: ") + std::strerror(errno);
        return false;
    }
    if (!S_ISREG(st.st_mode) || S_ISLNK(st.st_mode)) {
        error = "package is not a regular non-symlink file";
        return false;
    }
    if ((st.st_mode & (S_IWGRP | S_IWOTH)) != 0) {
        error = "package is group/world writable";
        return false;
    }
    const auto euid = ::geteuid();
    if (st.st_uid != euid && st.st_uid != 0) {
        error = "package is not owned by the current user or root";
        return false;
    }
    if (st.st_size <= 0 || static_cast<std::uint64_t>(st.st_size) > kMaxPackageBytes) {
        error = "package size is outside the supported bound";
        return false;
    }
    return true;
}

bool verify_package_identity(const std::filesystem::path& path, const struct stat& expected,
                             std::string& error) {
    struct stat current {};
    if (!capture_package_identity(path, current, error)) return false;
    if (current.st_dev != expected.st_dev || current.st_ino != expected.st_ino ||
        current.st_size != expected.st_size ||
        current.st_mtime != expected.st_mtime) {
        error = "staged package identity changed during verification";
        return false;
    }
    return true;
}

bool stage_offline_package_copy(const std::filesystem::path& source,
                                TempDirectoryGuard& guard,
                                std::filesystem::path& staged_path,
                                struct stat& staged_stat,
                                std::string& format, std::uint64_t& package_size,
                                const std::function<void()>& after_source_open,
                                std::string& reason, std::string& error) {
    reason.clear();
    error.clear();
    const int source_fd = ::open(source.c_str(),
                                 O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (source_fd < 0) {
        reason = "package_untrusted";
        error = errno == ELOOP ? "package path is a symlink; provide the original regular package file" :
            (errno == EACCES ? "Cannot read package. Use a readable, private copy owned by your user or root." :
                               "Cannot open package securely. Check that the file exists and is readable.");
        return false;
    }
    Fd source_guard(source_fd);
    struct stat st {};
    if (::fstat(source_fd, &st) != 0) {
        reason = "package_untrusted";
        error = "cannot inspect package";
        return false;
    }
    if (!S_ISREG(st.st_mode)) {
        reason = "package_untrusted";
        error = "package is not a regular file";
        return false;
    }
    const auto euid = ::geteuid();
    if (st.st_uid != euid && st.st_uid != 0) {
        reason = "package_untrusted";
        error = "Package must be owned by your user or root. Copy the authenticated package to a private directory you own.";
        return false;
    }
    if ((st.st_mode & (S_IWGRP | S_IWOTH)) != 0) {
        reason = "package_untrusted";
        error = "Package is group/world writable. On your trusted private copy, run chmod go-w PATH (or chmod 600 PATH), then retry with the authenticated SHA-256.";
        return false;
    }
    if (st.st_size <= 0 || static_cast<std::uint64_t>(st.st_size) > kMaxPackageBytes) {
        reason = "package_size_invalid";
        error = "package size is outside the supported bound";
        return false;
    }
    std::array<unsigned char, 8> prefix{};
    const auto prefix_bytes = ::pread(source_fd, prefix.data(), prefix.size(), 0);
    if (prefix_bytes < 0) {
        reason = "package_untrusted";
        error = "cannot read package header";
        return false;
    }
    constexpr std::array<unsigned char, 8> ar_magic{{'!', '<', 'a', 'r', 'c', 'h', '>', '\n'}};
    if (prefix_bytes == static_cast<ssize_t>(prefix.size()) && prefix == ar_magic) {
        format = "deb";
    } else if (prefix_bytes >= 2 && prefix[0] == '#' && prefix[1] == '!') {
        format = "run";
    } else {
        reason = "package_header_invalid";
        error = "package format is not a supported NVIDIA .run or Debian .deb archive";
        return false;
    }
    const std::uint64_t max_size = format == "deb" ? kMaxDebPackageBytes : kMaxPackageBytes;
    if (static_cast<std::uint64_t>(st.st_size) > max_size) {
        reason = "package_size_invalid";
        error = "package size is outside the supported bound";
        return false;
    }
    package_size = static_cast<std::uint64_t>(st.st_size);
    std::string temp_error;
    if (!create_private_temp_directory(guard, temp_error)) {
        reason = "temporary_directory_failed";
        error = temp_error;
        return false;
    }
    staged_path = guard.path / "offline-package";
    const int out_fd = ::open(staged_path.c_str(),
                              O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (out_fd < 0) {
        reason = "package_staging_failed";
        error = "cannot create private staged package";
        return false;
    }
    Fd out_guard(out_fd);
    if (::fstat(out_fd, &staged_stat) != 0) {
        reason = "package_staging_failed";
        error = "cannot inspect private staged package";
        return false;
    }
    if (after_source_open) after_source_open();
    std::uint64_t remaining = package_size;
    std::array<unsigned char, 65536> buffer{};
    while (remaining > 0) {
        const auto chunk = static_cast<std::size_t>(std::min<std::uint64_t>(remaining, buffer.size()));
        const auto n = ::read(source_fd, buffer.data(), chunk);
        if (n < 0) {
            if (errno == EINTR) continue;
            reason = "package_staging_failed";
            error = "cannot read source package";
            return false;
        }
        if (n == 0) {
            reason = "package_untrusted";
            error = "source package was truncated during staging";
            return false;
        }
        std::size_t written = 0;
        const auto amount = static_cast<std::size_t>(n);
        while (written < amount) {
            const auto result = ::write(out_fd, buffer.data() + written, amount - written);
            if (result > 0) { written += static_cast<std::size_t>(result); continue; }
            if (result < 0 && errno == EINTR) continue;
            reason = "package_staging_failed";
            error = "cannot write private staged package";
            return false;
        }
        remaining -= amount;
    }
    if (::fsync(out_fd) != 0 || ::fchmod(out_fd, 0600) != 0) {
        reason = "package_staging_failed";
        error = "cannot sync private staged package";
        return false;
    }
    if (::fstat(out_fd, &staged_stat) != 0 || staged_stat.st_size != st.st_size) {
        reason = "package_staging_failed";
        error = "private staged package size mismatch";
        return false;
    }
    return true;
}

} // namespace
#endif

InstallResult install_verified_package(const InstallRequest& request) {
    const auto started = Clock::now();
    InstallResult result;
    auto say = [&](std::string_view message) { if (request.progress) request.progress(message); };
    if (!valid_driver_version(request.driver_version) ||
        !valid_architecture(request.architecture)) {
        result.reason = "invalid_driver_or_architecture";
        result.detail = "driver version and host architecture must be explicit";
        return result;
    }
    if (request.driver_stack == "wsl2") {
        result.reason = "unsupported_wsl2";
        result.detail = "WSL2 uses the Windows WDDM driver; native Linux NVAPI package is not applicable";
        return result;
    }
    if (request.driver_stack == "community_nvdriver") {
        result.reason = "unsupported_community_driver";
        result.detail = "community NVIDIA drivers expose no genuine advanced thermal channels";
        return result;
    }
    if (host_architecture() != request.architecture) {
        result.reason = "architecture_mismatch";
        result.detail = "package architecture must match this host";
        return result;
    }
    if (!all_hex(request.expected_sha256, 64, false)) {
        result.reason = "invalid_expected_sha256";
        result.detail = "expected package SHA-256 must be 64 hexadecimal characters";
        return result;
    }
    const auto expected = lower_ascii(request.expected_sha256);
    std::string error;
#ifndef _WIN32
    TempDirectoryGuard offline_stage;
    std::filesystem::path working_package = request.package_path;
    struct stat package_identity {};
    std::string format, format_error;
    std::uint64_t package_size = 0;
    if (!request.package_is_private_staged) {
        std::string stage_reason, stage_error;
        if (!stage_offline_package_copy(request.package_path, offline_stage, working_package,
                                        package_identity, format, package_size,
                                        request.test_after_source_open,
                                        stage_reason, stage_error)) {
            result.reason = stage_reason.empty() ? "package_untrusted" : stage_reason;
            result.detail = stage_error;
            return result;
        }
        std::string staged_format;
        if (!detect_package_format(working_package, staged_format, format_error) ||
            staged_format != format) {
            result.reason = "package_header_invalid";
            result.detail = format_error.empty() ? "staged package format changed" : format_error;
            return result;
        }
        std::error_code size_ec;
        const auto staged_size = std::filesystem::file_size(working_package, size_ec);
        if (size_ec || staged_size != package_size) {
            result.reason = "package_staging_failed";
            result.detail = "private staged package size mismatch";
            return result;
        }
    } else {
        if (!detail::validate_package_file(request.package_path, error)) {
            result.reason = "package_untrusted";
            result.detail = error;
            return result;
        }
        if (!capture_package_identity(working_package, package_identity, error)) {
            result.reason = "package_untrusted";
            result.detail = error;
            return result;
        }
        if (!detect_package_format(working_package, format, format_error)) {
            result.reason = "package_header_invalid";
            result.detail = format_error;
            return result;
        }
        package_size = static_cast<std::uint64_t>(package_identity.st_size);
    }
    if (!request.package_format.empty() && request.package_format != format) {
        result.reason = "package_format_mismatch";
        result.detail = "package content does not match the resolved package format";
        return result;
    }
    if (package_size == 0 ||
        (format == "deb" && package_size > kMaxDebPackageBytes) ||
        package_size > kMaxPackageBytes) {
        result.reason = "package_size_invalid";
        result.detail = "package size is outside the supported bound";
        return result;
    }
    const auto package_name = request.package_path.filename().string();
    if (!angled_valid_filename(package_name)) {
        result.reason = "package_filename_invalid";
        result.detail = "package filename is unsafe or too long";
        return result;
    }
    std::string acquisition = request.acquisition_method;
    if (acquisition.empty()) acquisition = format == "deb" ? "offline_deb" : "offline_run";
    if (!valid_acquisition_method(acquisition) ||
        ((acquisition.find("deb") != std::string::npos) != (format == "deb"))) {
        result.reason = "acquisition_method_invalid";
        result.detail = "acquisition method conflicts with package format";
        return result;
    }
    std::string source_url = request.source_url;
    if (source_url.empty()) {
        source_url = format == "run" ? official_package_url(request.driver_version, request.architecture)
                                     : "offline:" + package_name;
    }
    std::string package_version = request.package_version;
    std::string package_revision = request.package_revision;
    if (format == "deb" && package_version.empty()) {
        const std::string prefix = "libnvidia-api1_";
        const std::string suffix = "_" + std::string(request.architecture == "x86_64" ? "amd64" : "arm64") + ".deb";
        if (package_name.rfind(prefix, 0) == 0 && package_name.size() > prefix.size() + suffix.size() &&
            package_name.compare(package_name.size() - suffix.size(), suffix.size(), suffix) == 0) {
            const auto middle = package_name.substr(prefix.size(),
                package_name.size() - prefix.size() - suffix.size());
            std::string upstream, revision, version_error;
            if (detail::parse_deb_version(middle, upstream, revision, version_error) &&
                upstream == request.driver_version) {
                package_version = middle;
                package_revision = revision;
            }
        }
    }
    say("Verifying integrity");
    std::string hash_error;
    const auto package_sha = tst::crypto::file_sha256(working_package, hash_error);
    if (package_sha.empty() || package_sha != expected) {
        result.reason = "package_sha256_mismatch";
        result.detail = "official package SHA-256 does not match the expected digest";
        return result;
    }
    if (request.test_after_authentication) request.test_after_authentication();
    if (!verify_package_identity(working_package, package_identity, error)) {
        result.reason = "package_changed_during_verification";
        result.detail = error;
        return result;
    }
    std::uint64_t payload_offset = 0;
    if (format == "run" &&
        !detail::parse_package_header(working_package, request.driver_version,
                                      request.architecture, payload_offset, error)) {
        result.reason = "package_header_invalid";
        result.detail = error;
        return result;
    }
    if (request.test_before_extraction) request.test_before_extraction();
    if (!verify_package_identity(working_package, package_identity, error)) {
        result.reason = "package_changed_during_verification";
        result.detail = error;
        return result;
    }
    result.package_sha256 = package_sha;
    result.source_url = source_url;
    result.package_filename = package_name;
    result.package_format = format;
    result.acquisition_method = acquisition;
    result.package_bytes = package_size;
    const auto root = install_root(request.data_directory);
    if (root.empty()) {
        result.reason = "data_directory_unavailable";
        result.detail = "cannot determine per-user data directory";
        return result;
    }
    CacheUpdateLock install_lock;
    std::string install_lock_error;
    if (!install_lock.acquire(root.parent_path(), install_lock_error, 30)) {
        result.reason = "private_directory_unsafe";
        result.detail = install_lock_error;
        return result;
    }
    const auto arch_dir = root / "versions" / request.architecture;
    if (!ensure_private_directory(root, error) || !ensure_private_directory(root / "versions", error) ||
        !ensure_private_directory(arch_dir, error)) {
        result.reason = "private_directory_unsafe";
        result.detail = error;
        return result;
    }
    static std::atomic<std::uint64_t> sequence{0};
    const auto staging_sequence = sequence.fetch_add(1, std::memory_order_relaxed) + 1;
    const auto staging = arch_dir / (".tmp-" + request.driver_version + "-" +
        std::to_string(static_cast<long long>(::getpid())) + "-" + std::to_string(staging_sequence));
    if (::mkdir(staging.c_str(), 0700) != 0) {
        result.reason = "staging_directory_failed";
        result.detail = std::strerror(errno);
        return result;
    }
    struct StagingCleanup {
        std::filesystem::path path;
        bool keep = false;
        ~StagingCleanup() {
            if (keep) return;
            std::error_code ec;
            std::filesystem::remove_all(path, ec);
        }
    } cleanup{staging};
    std::vector<std::string> extracted_notices;
    say("Extracting NVAPI");
    const bool extracted = format == "deb"
        ? detail::extract_deb_package(working_package, staging, request.driver_version,
                                      request.architecture, request.xz_executable,
                                      request.extraction_timeout_ms, extracted_notices, error)
        : detail::extract_package_payload(working_package, payload_offset, staging,
                                          request.driver_version, request.architecture,
                                          request.zstd_executable, request.extraction_timeout_ms,
                                          extracted_notices, error);
    if (!extracted) {
        result.reason = "package_extraction_invalid";
        result.detail = error;
        return result;
    }
    const auto library_path = staging / detail::kPackageTarget;
    say("Validating compatibility");
    if (!detail::validate_elf_library(library_path, request.architecture,
                                      request.driver_version, error)) {
        result.reason = "library_identity_invalid";
        result.detail = error;
        return result;
    }
    const auto library_sha = tst::crypto::file_sha256(library_path, hash_error);
    if (library_sha.empty()) {
        result.reason = "library_hash_failed";
        result.detail = hash_error;
        return result;
    }
    const auto version_key = request.architecture + "/" + request.driver_version;
    const auto library_relative = "versions/" + version_key + "/" + detail::kPackageTarget;
    std::vector<std::string> notice_relatives;
    for (const auto& notice : extracted_notices)
        notice_relatives.push_back("versions/" + version_key + "/" + notice);
    Manifest manifest;
    manifest.architecture = request.architecture;
    manifest.driver_version = request.driver_version;
    manifest.driver_stack = request.driver_stack;
    manifest.package_filename = package_name;
    manifest.package_sha256 = package_sha;
    manifest.source_url = source_url;
    manifest.version_key = version_key;
    manifest.library_relative = library_relative;
    manifest.library_sha256 = library_sha;
    manifest.notices = notice_relatives;
    manifest.acquisition_method = acquisition;
    manifest.package_format = format;
    manifest.package_version = package_version;
    manifest.package_revision = package_revision;
    manifest.package_bytes = package_size;
    manifest.repository_identity = request.repository_identity;
    manifest.repository_url = request.repository_url;
    manifest.signing_key_fingerprint = normalize_fingerprint(request.signing_key_fingerprint);
    manifest.signing_key_uid = request.signing_key_uid;
    manifest.repository_metadata_bytes = request.repository_metadata_bytes;
    manifest.metadata_network_bytes = request.network.metadata_body_bytes;
    manifest.total_network_bytes = request.network.body_bytes;
    manifest.application_payload_bytes = request.network.application_payload_bytes;
    manifest.network_header_bytes = request.network.header_bytes;
    manifest.network_transport_bytes = request.network.transport_bytes();
    manifest.transport_overhead_bytes = request.network.overhead_bytes();
    manifest.failed_attempt_bytes = request.network.failed_attempt_bytes;
    manifest.cache_read_bytes = request.network.cache_read_bytes;
    manifest.cache_write_bytes = request.network.cache_write_bytes;
    manifest.accounting_present = true;
    manifest.network_accounting_complete = request.network.complete;
    manifest.cache_utilization = request.cache_utilization.empty() ? "none" : request.cache_utilization;
    manifest.fallback_reason = request.fallback_reason;
    manifest.installation_status = "installed_private";
    const auto preliminary = manifest_json(manifest);
    Manifest verified_manifest;
    std::string manifest_error;
    if (preliminary.empty() || !parse_manifest(preliminary, verified_manifest, manifest_error)) {
        result.reason = "manifest_serialization_failed";
        result.detail = manifest_error.empty() ? "manifest serialization failed" : manifest_error;
        return result;
    }
    const auto final_dir = arch_dir / request.driver_version;
    const auto backup_sequence = sequence.fetch_add(1, std::memory_order_relaxed) + 1;
    const auto backup_dir = arch_dir / (".old-" + request.driver_version + "-" +
        std::to_string(static_cast<long long>(::getpid())) + "-" + std::to_string(backup_sequence));
    bool had_backup = false;
    if (::rename(final_dir.c_str(), backup_dir.c_str()) == 0) had_backup = true;
    else if (errno != ENOENT) {
        result.reason = "install_rename_failed";
        result.detail = std::strerror(errno);
        return result;
    }
    if (::rename(staging.c_str(), final_dir.c_str()) != 0) {
        result.reason = "install_rename_failed";
        result.detail = std::strerror(errno);
        if (had_backup) ::rename(backup_dir.c_str(), final_dir.c_str());
        return result;
    }
    cleanup.keep = true;
    auto rollback = [&]() {
        std::error_code remove_ec;
        std::filesystem::remove_all(final_dir, remove_ec);
        if (had_backup) (void)::rename(backup_dir.c_str(), final_dir.c_str());
    };
    say("Probing thermal capabilities");
    ProviderOptions options;
    options.enabled = true;
    options.pci = request.pci;
    options.driver_version = request.driver_version;
    options.driver_stack = request.driver_stack;
    options.library_path = (final_dir / detail::kPackageTarget).string();
    result.probe = probe_aurel_thermal(options);
    manifest.probe_present = true;
    manifest.probe_state = result.probe.state;
    manifest.probe_reason = result.probe.reason;
    manifest.hotspot_supported = result.probe.hotspot.valid;
    manifest.memory_junction_supported = result.probe.memory_junction.valid;
    manifest.capability_mask_known = result.probe.capability_mask_known;
    manifest.capability_mask = result.probe.capability_mask;
    const auto elapsed_ms = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
        Clock::now() - started).count());
    manifest.installation_duration_ms = request.prior_duration_ms + elapsed_ms;
    const auto manifest_text = manifest_json(manifest);
    if (manifest_text.empty() ||
        !write_atomic_file(final_dir / kManifestName, manifest_text, 0600, error) ||
        !write_atomic_file(root / kManifestName, manifest_text, 0600, error)) {
        rollback();
        result.reason = "manifest_install_failed";
        result.detail = error.empty() ? "manifest serialization failed" : error;
        return result;
    }
    if (had_backup) {
        std::error_code remove_ec;
        std::filesystem::remove_all(backup_dir, remove_ec);
    }
    (void)fsync_directory(arch_dir, error);
    result.ok = true;
    result.state = "installed_private";
    result.reason = "private_installation_verified";
    result.version_key = version_key;
    result.library_sha256 = library_sha;
    result.package_sha256 = package_sha;
    result.notices = notice_relatives;
    result.acquisition_method = acquisition;
    result.package_format = format;
    result.package_filename = package_name;
    result.package_version = package_version;
    result.package_revision = package_revision;
    result.package_bytes = package_size;
    result.repository_identity = request.repository_identity;
    result.repository_url = request.repository_url;
    result.signing_key_fingerprint = manifest.signing_key_fingerprint;
    result.signing_key_uid = request.signing_key_uid;
    result.repository_metadata_bytes = request.repository_metadata_bytes;
    result.metadata_network_bytes = request.network.metadata_body_bytes;
    result.total_network_bytes = request.network.body_bytes;
    result.application_payload_bytes = request.network.application_payload_bytes;
    result.network_header_bytes = request.network.header_bytes;
    result.network_transport_bytes = request.network.transport_bytes();
    result.transport_overhead_bytes = request.network.overhead_bytes();
    result.failed_attempt_bytes = request.network.failed_attempt_bytes;
    result.cache_read_bytes = request.network.cache_read_bytes;
    result.cache_write_bytes = request.network.cache_write_bytes;
    result.network_accounting_complete = request.network.complete;
    result.network_accounting_present = true;
    result.network = request.network;
    result.installation_duration_ms = manifest.installation_duration_ms;
    result.cache_utilization = manifest.cache_utilization;
    result.fallback_reason = request.fallback_reason;
    return result;
#else
    result.reason = "unsupported_platform";
    result.detail = "private advanced thermal installation is supported on Linux only; Windows uses trusted System32 nvapi64.dll";
    return result;
#endif
}

bool remove_private_installation(const std::filesystem::path& data_directory, std::string& error) {
#ifdef _WIN32
    (void)data_directory;
    error = "Windows uses trusted System32 nvapi64.dll; no private installation is managed";
    return false;
#else
    const auto root = install_root(data_directory);
    if (root.empty()) { error = "cannot determine private data directory"; return false; }
    std::error_code ec;
    const auto status = std::filesystem::symlink_status(root, ec);
    if (ec || !std::filesystem::exists(status)) return true;
    CacheUpdateLock remove_lock;
    std::string lock_error;
    if (!remove_lock.acquire(root.parent_path(), lock_error, 30)) {
        error = lock_error;
        return false;
    }
    const auto locked_status = std::filesystem::symlink_status(root, ec);
    if (ec || !std::filesystem::exists(locked_status)) return true;
    if (!trusted_directory(root, true, error)) return false;
    std::filesystem::remove_all(root, ec);
    if (ec) { error = "cannot remove private installation: " + ec.message(); return false; }
    // The authenticated acquisition cache and its monotonic rollback state are
    // intentionally preserved: ordinary removal only deletes the private
    // installed library/manifest tree. This avoids invalidating active cache
    // lock inodes and makes later reinstallation use verified cache entries.
    return true;
#endif
}

InstallResult install_online(const Context& context,
                             const std::filesystem::path& data_directory,
                             const std::function<void(std::string_view)>& progress,
                             const InstallOptions& options) {
    const auto started = Clock::now();
    auto say = [&](std::string_view message) { if (progress) progress(message); };
    auto elapsed_ms = [&]() -> std::uint64_t {
        return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
            Clock::now() - started).count());
    };
    auto bounded = [](std::string value, std::size_t limit) {
        if (value.size() > limit) { value.resize(limit); }
        for (auto& c : value) if (static_cast<unsigned char>(c) < 32) c = ' ';
        return value;
    };
    InstallResult result;
#ifdef _WIN32
    (void)data_directory;
    result.skipped = true;
    result.state = "unsupported_platform";
    result.reason = "windows_uses_system_nvapi";
    result.detail = "Windows uses trusted System32 nvapi64.dll; no private NVIDIA DLL is downloaded";
    return result;
#else
    if (!context.linux_supported) {
        result.skipped = true;
        result.state = "unsupported_platform";
        result.reason = "installer_supported_on_linux_only";
        result.detail = "advanced thermal installer extraction is supported on Linux only";
        return result;
    }
    if (context.driver_stack == "wsl2") {
        result.reason = "unsupported_wsl2";
        result.detail = "WSL2 uses the Windows WDDM driver; native Linux NVAPI package is not applicable";
        return result;
    }
    if (context.driver_stack == "community_nvdriver") {
        result.reason = "unsupported_community_driver";
        result.detail = "community NVIDIA drivers expose no genuine advanced thermal channels";
        return result;
    }
    NetworkAccounting invocation = options.prior_network;
    auto apply_current_accounting = [&](InstallResult& target, bool historical_only) {
        target.network = invocation;
        if (historical_only) return;
        target.network_accounting_present = true;
        target.network_accounting_complete = invocation.complete;
        target.metadata_network_bytes = invocation.metadata_body_bytes;
        target.total_network_bytes = invocation.body_bytes;
        target.application_payload_bytes = invocation.application_payload_bytes;
        target.network_header_bytes = invocation.header_bytes;
        target.network_transport_bytes = invocation.transport_bytes();
        target.transport_overhead_bytes = invocation.overhead_bytes();
        target.failed_attempt_bytes = invocation.failed_attempt_bytes;
        target.cache_read_bytes = invocation.cache_read_bytes;
        target.cache_write_bytes = invocation.cache_write_bytes;
    };
    const auto arch = context.architecture.empty() ? host_architecture() : context.architecture;
    say("Checking existing thermal library availability");
    const auto current = check_status(context, data_directory, true, false);
    if (current.system_library_available) {
        result.ok = true;
        result.skipped = true;
        result.state = "system_available";
        result.reason = "system_library_available";
        result.detail = "system NVAPI library already available; no private download performed";
        apply_current_accounting(result, false);
        result.probe = probe_aurel_thermal(ProviderOptions{true, context.pci, context.driver_version,
            context.driver_stack, {}});
        return result;
    }
    if (current.private_verified) {
        result.ok = true;
        result.skipped = true;
        result.state = "already_installed";
        result.reason = "private_installation_verified";
        result.detail = "verified private installation already present for this driver";
        result.version_key = current.version_key;
        result.library_sha256 = current.library_sha256;
        result.package_sha256 = current.package_sha256;
        result.source_url = current.source_url;
        result.notices = current.notices;
        result.acquisition_method = current.acquisition_method;
        result.package_format = current.package_format;
        result.package_filename = current.package_filename;
        result.package_version = current.package_version;
        result.package_revision = current.package_revision;
        result.package_bytes = current.package_bytes;
        result.repository_identity = current.repository_identity;
        result.repository_url = current.repository_url;
        result.signing_key_fingerprint = current.signing_key_fingerprint;
        result.signing_key_uid = current.signing_key_uid;
        result.repository_metadata_bytes = current.repository_metadata_bytes;
        result.metadata_network_bytes = current.metadata_network_bytes;
        result.total_network_bytes = current.total_network_bytes;
        result.application_payload_bytes = current.application_payload_bytes;
        result.network_header_bytes = current.network_header_bytes;
        result.network_transport_bytes = current.network_transport_bytes;
        result.transport_overhead_bytes = current.transport_overhead_bytes;
        result.failed_attempt_bytes = current.failed_attempt_bytes;
        result.cache_read_bytes = current.cache_read_bytes;
        result.cache_write_bytes = current.cache_write_bytes;
        result.network_accounting_complete = current.network_accounting_complete;
        result.network_accounting_present = current.network_accounting_present;
        result.installation_duration_ms = current.installation_duration_ms;
        result.cache_utilization = current.cache_utilization;
        result.fallback_reason = current.fallback_reason;
        result.network = invocation;
        result.probe = probe_aurel_thermal(ProviderOptions{true, context.pci, context.driver_version,
            context.driver_stack, {}});
        return result;
    }
    if (!valid_architecture(arch) || !valid_driver_version(context.driver_version)) {
        result.reason = "driver_identity_unavailable";
        result.detail = "an installed official NVIDIA driver and supported architecture are required";
        apply_current_accounting(result, false);
        return result;
    }
    if (context.driver_stack == "unknown") {
        result.reason = "driver_stack_unknown";
        result.detail = "cannot verify the installed NVIDIA driver stack or version";
        apply_current_accounting(result, false);
        return result;
    }
    auto resolution = resolve_standalone_package(context, data_directory, options.resolver, progress);
    merge_network_accounting(invocation, resolution.network);
    if (resolution.available) {
        TempDirectoryGuard temp;
        std::string temp_error;
        if (!create_private_temp_directory(temp, temp_error)) {
            result.reason = "temporary_directory_failed";
            result.detail = temp_error;
            apply_current_accounting(result, false);
            return result;
        }
        const auto cache_root = options.resolver.cache_directory.empty()
            ? cache_home_path() : options.resolver.cache_directory;
        const bool cache_enabled = options.resolver.use_cache && !cache_root.empty();
        std::filesystem::path package_path;
        bool package_from_cache = false;
        bool package_cache_rejected = false;
        if (cache_enabled) {
            const auto cached_package = cache_root / "packages" / (resolution.package_sha256 + ".deb");
            std::string cached_content, cache_error;
            bool present = false, rejected = false;
            (void)cache_read_file(cached_package, resolution.package_bytes, cached_content,
                                  present, rejected, cache_error, &invocation);
            if (rejected) package_cache_rejected = true;
            if (present && cached_content.size() == resolution.package_bytes &&
                sha256_bytes(cached_content) == resolution.package_sha256) {
                const auto cached_temp = temp.path / resolution.package_filename;
                std::string write_error;
                if (write_new_file(cached_temp, cached_content, 0600, write_error)) {
                    package_path = cached_temp;
                    package_from_cache = true;
                } else {
                    package_cache_rejected = true;
                }
            } else if (present) {
                package_cache_rejected = true;
            }
        }
        if (!package_from_cache) {
            say("Downloading package");
            const auto downloaded = temp.path / resolution.package_filename;
            FetchRequest fetch;
            fetch.url = resolution.package_url;
            fetch.output = downloaded;
            fetch.max_bytes = resolution.package_bytes;
            fetch.max_header_bytes = options.resolver.max_http_header_bytes;
            fetch.timeout_seconds = options.resolver.package_timeout_seconds;
            fetch.kind = FetchKind::package;
            FetchResponse response;
            std::string fetch_reason, fetch_detail;
            const bool fetch_ok = fetch_url(options.resolver, fetch, response, fetch_reason, fetch_detail);
            record_fetch_accounting(invocation, FetchKind::package, response, fetch_ok);
            if (!fetch_ok) {
                result.reason = fetch_reason;
                result.detail = fetch_detail;
                result.repository_identity = resolution.repository_identity;
                result.signing_key_fingerprint = resolution.signing_key_fingerprint;
                result.package_sha256 = resolution.package_sha256;
                result.package_bytes = resolution.package_bytes;
                result.source_url = resolution.package_url;
                apply_current_accounting(result, false);
                return result;
            }
            std::string content, read_error;
            if (!read_bounded_file(downloaded, resolution.package_bytes, content, read_error)) {
                mark_response_failed_accounting(invocation, response);
                result.reason = "package_integrity_mismatch";
                result.detail = "downloaded package is unavailable or exceeds the authenticated size";
                apply_current_accounting(result, false);
                return result;
            }
            if (content.size() != resolution.package_bytes ||
                sha256_bytes(content) != resolution.package_sha256) {
                mark_response_failed_accounting(invocation, response);
                result.reason = "package_integrity_mismatch";
                result.detail = "downloaded package does not match the authenticated size and SHA-256";
                apply_current_accounting(result, false);
                return result;
            }
            package_path = downloaded;
            invocation.application_payload_bytes += resolution.package_bytes;
            if (cache_enabled) {
                std::string cache_error;
                if (write_private_file(cache_root / "packages" /
                    (resolution.package_sha256 + ".deb"), content, cache_error)) {
                    invocation.cache_write_bytes += content.size();
                    if (options.test_after_package_cache_write)
                        options.test_after_package_cache_write();
                } else {
                    package_cache_rejected = true;
                }
            }
        }
        InstallRequest request;
        request.package_path = package_path;
        request.expected_sha256 = resolution.package_sha256;
        request.driver_version = context.driver_version;
        request.driver_stack = context.driver_stack;
        request.architecture = arch;
        request.data_directory = data_directory;
        request.pci = context.pci;
        request.source_url = resolution.package_url;
        request.acquisition_method = "official_nvidia_standalone_deb";
        request.package_format = "deb";
        request.repository_identity = resolution.repository_identity;
        request.repository_url = resolution.repository_url;
        request.signing_key_fingerprint = resolution.signing_key_fingerprint;
        request.signing_key_uid = resolution.signing_key_uid;
        request.package_version = resolution.package_version;
        request.package_revision = resolution.package_revision;
        request.package_bytes = resolution.package_bytes;
        request.repository_metadata_bytes = resolution.repository_metadata_bytes;
        request.metadata_network_bytes = invocation.metadata_body_bytes;
        request.total_network_bytes = invocation.body_bytes;
        request.network = invocation;
        request.package_is_private_staged = true;
        request.prior_duration_ms = elapsed_ms();
        std::string cache_state = resolution.cache_utilization;
        cache_state += package_from_cache ? "+package_cache_hit" : "+package_download";
        if (package_cache_rejected) cache_state += "+package_cache_rejected";
        request.cache_utilization = cache_state;
        request.xz_executable = options.resolver.xz_executable;
        request.zstd_executable = options.resolver.zstd_executable;
        request.progress = progress;
        auto installed = install_verified_package(request);
        installed.source_url = resolution.package_url;
        installed.repository_identity = resolution.repository_identity;
        installed.repository_url = resolution.repository_url;
        installed.signing_key_fingerprint = resolution.signing_key_fingerprint;
        installed.signing_key_uid = resolution.signing_key_uid;
        installed.repository_metadata_bytes = resolution.repository_metadata_bytes;
        installed.cache_utilization = cache_state;
        if (installed.ok) {
            installed.network = invocation;
        } else {
            apply_current_accounting(installed, false);
        }
        return installed;
    }

    result.fallback_reason = resolution.reason;
    if (network_configuration_failure(resolution.reason)) {
        result.state = "unavailable";
        result.reason = resolution.reason;
        result.detail = resolution.detail;
        apply_current_accounting(result, false);
        return result;
    }
    const auto run_url = official_package_url(context.driver_version, arch);
    const bool interactive_fallback = static_cast<bool>(options.fallback_consent);
    if (!options.allow_run_fallback && !interactive_fallback) {
        result.ok = false;
        result.state = "unavailable";
        result.reason = "lightweight_package_unavailable";
        result.detail = "lightweight package unavailable (" + resolution.reason +
            (resolution.detail.empty() ? std::string{} : ": " + resolution.detail) +
            "); no large .run archive was downloaded (explicit --advanced-thermal-run-fallback consent required)";
        result.repository_metadata_bytes = resolution.repository_metadata_bytes;
        result.cache_utilization = resolution.cache_utilization;
        apply_current_accounting(result, false);
        return result;
    }
    if (run_url.empty()) {
        result.state = "unavailable";
        result.reason = "unsupported_architecture";
        result.detail = "no official NVIDIA .run archive mapping for this architecture";
        apply_current_accounting(result, false);
        return result;
    }
    std::string size_error, size_reason;
    const auto run_size = probe_run_package_size(context, options.resolver, &size_error, &invocation, &size_reason);
    if (network_configuration_failure(size_reason)) {
        result.state = "unavailable";
        result.reason = size_reason;
        result.detail = size_error;
        apply_current_accounting(result, false);
        return result;
    }
    const auto fallback_reason_text = bounded(resolution.reason +
        (resolution.detail.empty() ? std::string{} : ": " + resolution.detail), 496);
    if (interactive_fallback &&
        !options.fallback_consent(run_size, size_error, fallback_reason_text)) {
        result.ok = false;
        result.state = "unavailable";
        result.reason = "large_run_fallback_declined";
        result.detail = "large .run fallback was declined; no large .run archive was downloaded";
        result.repository_metadata_bytes = resolution.repository_metadata_bytes;
        result.cache_utilization = resolution.cache_utilization;
        result.fallback_reason = fallback_reason_text;
        apply_current_accounting(result, false);
        return result;
    }
    if (run_size > 0) {
        say("Large .run fallback explicitly authorized; expected archive size " +
            std::to_string(run_size) + " bytes");
    } else {
        say("Large .run fallback explicitly authorized; expected archive size unknown");
    }
    TempDirectoryGuard temp;
    std::string temp_error;
    if (!create_private_temp_directory(temp, temp_error)) {
        result.reason = "temporary_directory_failed";
        result.detail = temp_error;
        apply_current_accounting(result, false);
        return result;
    }
    const auto checksum_path = temp.path / "checksum.sha256";
    const auto package_name = std::string("NVIDIA-Linux-") +
        (arch == "x86_64" ? "x86_64" : "aarch64") + "-" + context.driver_version + ".run";
    const auto package_path = temp.path / package_name;
    const auto checksum_url = official_checksum_url(context.driver_version, arch);
    FetchRequest checksum_fetch;
    checksum_fetch.url = checksum_url;
    checksum_fetch.output = checksum_path;
    checksum_fetch.max_bytes = kMaxListedFileBytes;
    checksum_fetch.max_header_bytes = options.resolver.max_http_header_bytes;
    checksum_fetch.timeout_seconds = 60;
    checksum_fetch.kind = FetchKind::checksum;
    FetchResponse checksum_response;
    std::string fetch_reason, fetch_detail;
    say("Downloading official NVIDIA package checksum");
    const bool checksum_ok = fetch_url(options.resolver, checksum_fetch, checksum_response,
                                       fetch_reason, fetch_detail);
    record_fetch_accounting(invocation, FetchKind::checksum, checksum_response, checksum_ok);
    if (!checksum_ok) {
        result.reason = map_repository_fetch_reason(fetch_reason) == "repository_download_failed"
            ? "checksum_download_failed" : map_repository_fetch_reason(fetch_reason);
        result.detail = fetch_detail;
        apply_current_accounting(result, false);
        return result;
    }
    std::string checksum_text, read_error;
    if (!read_bounded_file(checksum_path, kMaxListedFileBytes, checksum_text, read_error)) {
        mark_response_failed_accounting(invocation, checksum_response);
        result.reason = "checksum_read_failed";
        result.detail = read_error;
        apply_current_accounting(result, false);
        return result;
    }
    std::string expected_sha;
    if (!detail::parse_sha256sum(checksum_text, package_name, expected_sha, read_error)) {
        mark_response_failed_accounting(invocation, checksum_response);
        result.reason = "checksum_invalid";
        result.detail = read_error;
        apply_current_accounting(result, false);
        return result;
    }
    say("Downloading official NVIDIA .run archive (explicit fallback consent)");
    FetchRequest package_fetch;
    package_fetch.url = run_url;
    package_fetch.output = package_path;
    package_fetch.max_bytes = kMaxPackageBytes;
    package_fetch.max_header_bytes = options.resolver.max_http_header_bytes;
    package_fetch.timeout_seconds = options.resolver.run_timeout_seconds;
    package_fetch.kind = FetchKind::package;
    FetchResponse package_response;
    const bool package_ok = fetch_url(options.resolver, package_fetch, package_response,
                                      fetch_reason, fetch_detail);
    record_fetch_accounting(invocation, FetchKind::package, package_response, package_ok);
    if (!package_ok) {
        result.reason = map_repository_fetch_reason(fetch_reason) == "repository_download_failed"
            ? "package_download_failed" : map_repository_fetch_reason(fetch_reason);
        result.detail = fetch_detail;
        apply_current_accounting(result, false);
        return result;
    }
    std::error_code size_ec;
    const auto run_bytes = std::filesystem::file_size(package_path, size_ec);
    if (size_ec) {
        mark_response_failed_accounting(invocation, package_response);
        result.reason = "package_download_failed";
        result.detail = "downloaded .run archive size is unavailable";
        apply_current_accounting(result, false);
        return result;
    }
    invocation.application_payload_bytes += run_bytes;
    InstallRequest request;
    request.package_path = package_path;
    request.expected_sha256 = expected_sha;
    request.driver_version = context.driver_version;
    request.driver_stack = context.driver_stack;
    request.architecture = arch;
    request.data_directory = data_directory;
    request.pci = context.pci;
    request.source_url = run_url;
    request.acquisition_method = "official_nvidia_run_fallback";
    request.package_format = "run";
    request.repository_identity = "download.nvidia.com/XFree86";
    request.repository_url = run_url;
    request.package_bytes = run_bytes;
    request.repository_metadata_bytes = resolution.repository_metadata_bytes + checksum_text.size();
    request.metadata_network_bytes = invocation.metadata_body_bytes;
    request.total_network_bytes = invocation.body_bytes;
    request.network = invocation;
    request.package_is_private_staged = true;
    request.prior_duration_ms = elapsed_ms();
    request.cache_utilization = "none";
    request.fallback_reason = bounded(resolution.reason +
        (resolution.detail.empty() ? std::string{} : ": " + resolution.detail), 496);
    request.zstd_executable = options.resolver.zstd_executable;
    request.progress = progress;
    auto installed = install_verified_package(request);
    if (installed.ok) {
        installed.fallback_reason = request.fallback_reason;
        installed.repository_identity = request.repository_identity;
        installed.repository_url = request.repository_url;
        installed.repository_metadata_bytes = request.repository_metadata_bytes;
        installed.network = invocation;
        installed.package_bytes = run_bytes;
    } else {
        installed.fallback_reason = request.fallback_reason;
        installed.repository_identity = request.repository_identity;
        installed.repository_url = request.repository_url;
        installed.repository_metadata_bytes = request.repository_metadata_bytes;
        if (installed.reason == "package_sha256_mismatch")
            invocation.application_payload_bytes = 0;
        apply_current_accounting(installed, false);
    }
    return installed;
#endif
}

namespace detail {
bool test_fetch_url(const ResolverOptions& options, const FetchRequest& request,
                    FetchResponse& response, std::string& reason, std::string& detail,
                    NetworkAccounting& accounting) {
#ifndef _WIN32
    NetworkAccounting local;
    const bool ok = fetch_url(options, request, response, reason, detail);
    record_fetch_accounting(local, request.kind, response, ok);
    accounting = local;
    return ok;
#else
    (void)options; (void)request; (void)response; (void)reason; (void)detail; (void)accounting;
    reason = "unsupported_platform";
    detail = "bounded downloader test entry point is Linux-only";
    return false;
#endif
}
} // namespace detail
} // namespace tst::aurel::installer
