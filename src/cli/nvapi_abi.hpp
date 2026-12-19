// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
//
// Minimal NVIDIA NVAPI ABI compatibility layer for the optional Aurel thermal
// provider. Interface IDs, signed fixed-point encoding, structure layouts and
// version encoding are independently transcribed from the OBS-003D research
// receipts (OBS-003D, OBS-003D-L1/L2/L3) and publicly documented NVIDIA
// interfaces. No NVIDIA source code or header text is vendored here.
#pragma once

#include <cstddef>
#include <cstdint>

namespace tst::aurel::nvapi {

using NvU8 = std::uint8_t;
using NvU16 = std::uint16_t;
using NvU32 = std::uint32_t;
using NvS32 = std::int32_t;
using NvPhysicalGpuHandle = void*;

constexpr NvU32 kMaxPhysicalGpus = 64;
constexpr NvU32 kShortStringMax = 64;
constexpr NvU32 kMaxThermalSensorsPerGpu = 3;
constexpr NvU32 kThermalSensorReservedCount = 8;
constexpr NvU32 kThermalSensorTemperatureCount = 32;

constexpr NvU32 kInterfaceInitialize = 0x0150E828u;
constexpr NvU32 kInterfaceUnload = 0xD22BDD7Eu;
constexpr NvU32 kInterfaceGetErrorMessage = 0x6C2D048Cu;
constexpr NvU32 kInterfaceGetInterfaceVersionString = 0x01053FA5u;
constexpr NvU32 kInterfaceEnumPhysicalGpus = 0xE5AC921Fu;
constexpr NvU32 kInterfaceGpuGetFullName = 0xCEEE8E9Fu;
constexpr NvU32 kInterfaceGpuGetBusId = 0x1BE0B8E5u;
constexpr NvU32 kInterfaceGpuGetBusSlotId = 0x2A0A350Fu;
constexpr NvU32 kInterfaceGpuGetPciIdentifiers = 0x2DDFB66Eu;
constexpr NvU32 kInterfaceGpuGetThermalSettings = 0xE3640A56u;
constexpr NvU32 kInterfaceGpuGetThermalSensors = 0x65FE3AADu;
constexpr NvU32 kInterfaceGpuGetArchInfo = 0xD8265D24u;

enum class Status : std::int32_t {
    Ok = 0,
    Error = -1,
    LibraryNotFound = -2,
    NoImplementation = -3,
    ApiNotInitialized = -4,
    InvalidArgument = -5,
    NvidiaDeviceNotFound = -6,
    EndEnumeration = -7,
    InvalidHandle = -8,
    IncompatibleStructVersion = -9,
    HandleInvalidated = -10,
    NotSupported = -104,
    FunctionNotFound = -136,
    DeviceBusy = -108
};

enum class ThermalTarget : std::int32_t {
    Gpu = 1,
    Memory = 2,
    All = 15
};

constexpr NvU32 make_version(std::size_t size, NvU32 version) {
    return static_cast<NvU32>(size) | (version << 16);
}

struct NvThermalSensor {
    NvS32 controller;
    NvS32 default_min_temp;
    NvS32 default_max_temp;
    NvS32 current_temp;
    NvS32 target;
};

struct NvGpuThermalSettings {
    NvU32 version;
    NvU32 count;
    NvThermalSensor sensor[kMaxThermalSensorsPerGpu];
};

struct NvThermalSensors {
    NvU32 version;
    NvU32 mask;
    NvS32 reserved[kThermalSensorReservedCount];
    NvS32 temperatures[kThermalSensorTemperatureCount];
};

struct NvGpuArchInfo {
    NvU32 version;
    NvU32 architecture;
    NvU32 implementation;
    NvU32 revision;
};

constexpr NvU32 kThermalSettingsVersion = make_version(sizeof(NvGpuThermalSettings), 2);
constexpr NvU32 kThermalSensorsVersion = make_version(sizeof(NvThermalSensors), 2);
constexpr NvU32 kArchInfoVersion = make_version(sizeof(NvGpuArchInfo), 2);

static_assert(sizeof(NvThermalSensor) == 20);
static_assert(offsetof(NvThermalSensor, controller) == 0);
static_assert(offsetof(NvThermalSensor, default_min_temp) == 4);
static_assert(offsetof(NvThermalSensor, default_max_temp) == 8);
static_assert(offsetof(NvThermalSensor, current_temp) == 12);
static_assert(offsetof(NvThermalSensor, target) == 16);

static_assert(sizeof(NvGpuThermalSettings) == 68);
static_assert(offsetof(NvGpuThermalSettings, version) == 0);
static_assert(offsetof(NvGpuThermalSettings, count) == 4);
static_assert(offsetof(NvGpuThermalSettings, sensor) == 8);
static_assert(offsetof(NvGpuThermalSettings, sensor[1]) == 28);
static_assert(kThermalSettingsVersion == 0x00020044u);

static_assert(sizeof(NvThermalSensors) == 168);
static_assert(offsetof(NvThermalSensors, version) == 0);
static_assert(offsetof(NvThermalSensors, mask) == 4);
static_assert(offsetof(NvThermalSensors, reserved) == 8);
static_assert(offsetof(NvThermalSensors, temperatures) == 40);
static_assert(kThermalSensorsVersion == 0x000200A8u);

static_assert(sizeof(NvGpuArchInfo) == 16);
static_assert(offsetof(NvGpuArchInfo, version) == 0);
static_assert(offsetof(NvGpuArchInfo, architecture) == 4);
static_assert(offsetof(NvGpuArchInfo, implementation) == 8);
static_assert(offsetof(NvGpuArchInfo, revision) == 12);
static_assert(kArchInfoVersion == 0x00020010u);

constexpr NvU32 kArchitectureAmpere = 0x00000170u;
constexpr NvU32 kArchitectureAda = 0x00000190u;
constexpr NvU32 kArchitectureBlackwell = 0x000001B0u;
constexpr NvU32 kImplementationGa102 = 0x00000002u;
constexpr NvU32 kPciVendorNvidia = 0x10DEu;
constexpr NvU32 kPciDeviceRtx3080 = 0x220Au;

constexpr int kHotspotChannel = 1;
constexpr int kMemoryJunctionChannel = 9;

} // namespace tst::aurel::nvapi
