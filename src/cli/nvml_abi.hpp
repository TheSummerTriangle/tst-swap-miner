// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
//
// Minimal NVML ABI compatibility layer for runtime-loaded NVIDIA Management
// Library symbols. These declarations are interface facts independently
// transcribed from NVIDIA nvml.h (CUDA 13.5, header SHA-256
// 511c746edab90132529904e1674eaaa399094c34941b32886e0712bb018b6e98) and
// cross-checked against the NVML API reference. No NVIDIA source code or
// header text is vendored here. Compile-time assertions pin sizes, alignments,
// member offsets, enum values, field IDs and structure-version encoding.
#pragma once
#include <cstddef>
#include <cstdint>

#if defined(_MSC_VER)
#define TST_NVML_OFFSETOF(type, member) ((std::size_t)(&reinterpret_cast<const volatile char&>(((const type*)0)->member)))
#else
#define TST_NVML_OFFSETOF(type, member) offsetof(type, member)
#endif

enum nvmlReturn_t {
    NVML_SUCCESS = 0,
    NVML_ERROR_UNINITIALIZED = 1,
    NVML_ERROR_INVALID_ARGUMENT = 2,
    NVML_ERROR_NOT_SUPPORTED = 3,
    NVML_ERROR_NO_PERMISSION = 4,
    NVML_ERROR_ALREADY_INITIALIZED = 5,
    NVML_ERROR_NOT_FOUND = 6,
    NVML_ERROR_INSUFFICIENT_SIZE = 7,
    NVML_ERROR_INSUFFICIENT_POWER = 8,
    NVML_ERROR_DRIVER_NOT_LOADED = 9,
    NVML_ERROR_TIMEOUT = 10,
    NVML_ERROR_IRQ_ISSUE = 11,
    NVML_ERROR_LIBRARY_NOT_FOUND = 12,
    NVML_ERROR_FUNCTION_NOT_FOUND = 13,
    NVML_ERROR_CORRUPTED_INFOROM = 14,
    NVML_ERROR_GPU_IS_LOST = 15,
    NVML_ERROR_RESET_REQUIRED = 16,
    NVML_ERROR_OPERATING_SYSTEM = 17,
    NVML_ERROR_LIB_RM_VERSION_MISMATCH = 18,
    NVML_ERROR_IN_USE = 19,
    NVML_ERROR_MEMORY = 20,
    NVML_ERROR_NO_DATA = 21,
    NVML_ERROR_VGPU_ECC_NOT_SUPPORTED = 22,
    NVML_ERROR_INSUFFICIENT_RESOURCES = 23,
    NVML_ERROR_FREQ_NOT_SUPPORTED = 24,
    NVML_ERROR_ARGUMENT_VERSION_MISMATCH = 25,
    NVML_ERROR_DEPRECATED = 26,
    NVML_ERROR_NOT_READY = 27,
    NVML_ERROR_GPU_NOT_FOUND = 28,
    NVML_ERROR_INVALID_STATE = 29,
    NVML_ERROR_RESET_TYPE_NOT_SUPPORTED = 30,
    NVML_ERROR_UNKNOWN = 999,
};

struct nvmlDevice_st;
typedef nvmlDevice_st* nvmlDevice_t;

typedef enum nvmlTemperatureSensors_enum {
    NVML_TEMPERATURE_GPU = 0,
    NVML_TEMPERATURE_GPU_MAX = 1,
    NVML_TEMPERATURE_COUNT
} nvmlTemperatureSensors_t;

typedef enum nvmlTemperatureThresholds_enum {
    NVML_TEMPERATURE_THRESHOLD_SHUTDOWN = 0,
    NVML_TEMPERATURE_THRESHOLD_SLOWDOWN = 1,
    NVML_TEMPERATURE_THRESHOLD_MEM_MAX = 2,
    NVML_TEMPERATURE_THRESHOLD_GPU_MAX = 3,
    NVML_TEMPERATURE_THRESHOLD_ACOUSTIC_MIN = 4,
    NVML_TEMPERATURE_THRESHOLD_ACOUSTIC_CURR = 5,
    NVML_TEMPERATURE_THRESHOLD_ACOUSTIC_MAX = 6,
    NVML_TEMPERATURE_THRESHOLD_GPS_CURR = 7,
    NVML_TEMPERATURE_THRESHOLD_COUNT
} nvmlTemperatureThresholds_t;

typedef enum {
    NVML_THERMAL_TARGET_NONE = 0,
    NVML_THERMAL_TARGET_GPU = 1,
    NVML_THERMAL_TARGET_MEMORY = 2,
    NVML_THERMAL_TARGET_POWER_SUPPLY = 4,
    NVML_THERMAL_TARGET_BOARD = 8,
    NVML_THERMAL_TARGET_VCD_BOARD = 9,
    NVML_THERMAL_TARGET_VCD_INLET = 10,
    NVML_THERMAL_TARGET_VCD_OUTLET = 11,
    NVML_THERMAL_TARGET_ALL = 15,
    NVML_THERMAL_TARGET_UNKNOWN = -1,
} nvmlThermalTarget_t;

typedef enum {
    NVML_THERMAL_CONTROLLER_NONE = 0,
    NVML_THERMAL_CONTROLLER_GPU_INTERNAL,
    NVML_THERMAL_CONTROLLER_ADM1032,
    NVML_THERMAL_CONTROLLER_ADT7461,
    NVML_THERMAL_CONTROLLER_MAX6649,
    NVML_THERMAL_CONTROLLER_MAX1617,
    NVML_THERMAL_CONTROLLER_LM99,
    NVML_THERMAL_CONTROLLER_LM89,
    NVML_THERMAL_CONTROLLER_LM64,
    NVML_THERMAL_CONTROLLER_G781,
    NVML_THERMAL_CONTROLLER_ADT7473,
    NVML_THERMAL_CONTROLLER_SBMAX6649,
    NVML_THERMAL_CONTROLLER_VBIOSEVT,
    NVML_THERMAL_CONTROLLER_OS,
    NVML_THERMAL_CONTROLLER_NVSYSCON_CANOAS,
    NVML_THERMAL_CONTROLLER_NVSYSCON_E551,
    NVML_THERMAL_CONTROLLER_MAX6649R,
    NVML_THERMAL_CONTROLLER_ADT7473S,
    NVML_THERMAL_CONTROLLER_UNKNOWN = -1,
} nvmlThermalController_t;

#define NVML_MAX_THERMAL_SENSORS_PER_GPU 3

typedef struct {
    unsigned int count;
    struct {
        nvmlThermalController_t controller;
        int defaultMinTemp;
        int defaultMaxTemp;
        int currentTemp;
        nvmlThermalTarget_t target;
    } sensor[NVML_MAX_THERMAL_SENSORS_PER_GPU];
} nvmlGpuThermalSettings_t;

typedef struct {
    unsigned int version;
    nvmlTemperatureSensors_t sensorType;
    int temperature;
} nvmlTemperature_v1_t;
typedef nvmlTemperature_v1_t nvmlTemperature_t;

typedef struct {
    unsigned int version;
    int marginTemperature;
} nvmlMarginTemperature_v1_t;
typedef nvmlMarginTemperature_v1_t nvmlMarginTemperature_t;

#define NVML_STRUCT_VERSION(data, ver) (unsigned int)(sizeof(nvml##data##_v##ver##_t) | (ver << 24U))
#define nvmlTemperature_v1 NVML_STRUCT_VERSION(Temperature, 1)
#define nvmlMarginTemperature_v1 NVML_STRUCT_VERSION(MarginTemperature, 1)
#define nvmlFanSpeedInfo_v1 NVML_STRUCT_VERSION(FanSpeedInfo, 1)

typedef struct {
    unsigned int version;
    unsigned int fan;
    unsigned int speed;
} nvmlFanSpeedInfo_v1_t;
typedef nvmlFanSpeedInfo_v1_t nvmlFanSpeedInfo_t;
typedef unsigned int nvmlFanControlPolicy_t;

typedef enum nvmlValueType_enum {
    NVML_VALUE_TYPE_DOUBLE = 0,
    NVML_VALUE_TYPE_UNSIGNED_INT = 1,
    NVML_VALUE_TYPE_UNSIGNED_LONG = 2,
    NVML_VALUE_TYPE_UNSIGNED_LONG_LONG = 3,
    NVML_VALUE_TYPE_SIGNED_LONG_LONG = 4,
    NVML_VALUE_TYPE_SIGNED_INT = 5,
    NVML_VALUE_TYPE_UNSIGNED_SHORT = 6,
    NVML_VALUE_TYPE_COUNT
} nvmlValueType_t;

typedef union nvmlValue_st {
    double dVal;
    int siVal;
    unsigned int uiVal;
    unsigned long ulVal;
    unsigned long long ullVal;
    signed long long sllVal;
    unsigned short usVal;
} nvmlValue_t;

typedef struct nvmlFieldValue_st {
    unsigned int fieldId;
    unsigned int scopeId;
    long long timestamp;
    long long latencyUsec;
    nvmlValueType_t valueType;
    nvmlReturn_t nvmlReturn;
    nvmlValue_t value;
} nvmlFieldValue_t;


typedef struct {
    unsigned int gpu;
    unsigned int memory;
} nvmlUtilization_t;

typedef struct {
    unsigned long long total;
    unsigned long long free;
    unsigned long long used;
} nvmlMemory_t;

inline constexpr unsigned int NVML_CLOCK_GRAPHICS = 0;
inline constexpr unsigned int NVML_CLOCK_SM = 1;
inline constexpr unsigned int NVML_CLOCK_MEM = 2;

inline constexpr unsigned int NVML_FAN_POLICY_TEMPERATURE_CONTINOUS_SW = 0;
inline constexpr unsigned int NVML_FAN_POLICY_MANUAL = 1;

// Field IDs from nvml.h. Only the fields used by TST Swap Miner are declared.
inline constexpr unsigned int NVML_FI_DEV_MEMORY_TEMP = 82;
inline constexpr unsigned int NVML_FI_DEV_TOTAL_ENERGY_CONSUMPTION = 83;
inline constexpr unsigned int NVML_FI_DEV_POWER_AVERAGE = 185;
inline constexpr unsigned int NVML_FI_DEV_POWER_INSTANT = 186;
inline constexpr unsigned int NVML_FI_DEV_POWER_MIN_LIMIT = 187;
inline constexpr unsigned int NVML_FI_DEV_POWER_MAX_LIMIT = 188;
inline constexpr unsigned int NVML_FI_DEV_POWER_DEFAULT_LIMIT = 189;
inline constexpr unsigned int NVML_FI_DEV_POWER_CURRENT_LIMIT = 190;
inline constexpr unsigned int NVML_FI_DEV_ENERGY = 191;
inline constexpr unsigned int NVML_FI_DEV_POWER_REQUESTED_LIMIT = 192;
inline constexpr unsigned int NVML_FI_DEV_TEMPERATURE_SHUTDOWN_TLIMIT = 193;
inline constexpr unsigned int NVML_FI_DEV_TEMPERATURE_SLOWDOWN_TLIMIT = 194;
inline constexpr unsigned int NVML_FI_DEV_TEMPERATURE_MEM_MAX_TLIMIT = 195;
inline constexpr unsigned int NVML_FI_DEV_TEMPERATURE_GPU_MAX_TLIMIT = 196;
inline constexpr unsigned int NVML_FI_DEV_GPU_TEMP = 308;

// Clock event / throttle reason bitmasks (nvmlClocksEventReason*).
inline constexpr unsigned long long NVML_CLOCKS_EVENT_REASON_GPU_IDLE = 0x1ULL;
inline constexpr unsigned long long NVML_CLOCKS_EVENT_REASON_APPLICATIONS_CLOCKS_SETTING = 0x2ULL;
inline constexpr unsigned long long NVML_CLOCKS_EVENT_REASON_SW_POWER_CAP = 0x4ULL;
inline constexpr unsigned long long NVML_CLOCKS_EVENT_REASON_HW_SLOWDOWN = 0x8ULL;
inline constexpr unsigned long long NVML_CLOCKS_EVENT_REASON_SYNC_BOOST = 0x10ULL;
inline constexpr unsigned long long NVML_CLOCKS_EVENT_REASON_SW_THERMAL_SLOWDOWN = 0x20ULL;
inline constexpr unsigned long long NVML_CLOCKS_EVENT_REASON_HW_THERMAL_SLOWDOWN = 0x40ULL;
inline constexpr unsigned long long NVML_CLOCKS_EVENT_REASON_HW_POWER_BRAKE = 0x80ULL;
inline constexpr unsigned long long NVML_CLOCKS_EVENT_REASON_DISPLAY_CLOCK_SETTING = 0x100ULL;
inline constexpr unsigned long long NVML_CLOCKS_EVENT_REASON_BOARD_LIMIT = 0x200ULL;
inline constexpr unsigned long long NVML_CLOCKS_EVENT_REASON_RELIABILITY = 0x400ULL;

// Architecture constants (nvmlDeviceArchitecture_t is unsigned int).
inline constexpr unsigned int NVML_DEVICE_ARCH_KEPLER = 2;
inline constexpr unsigned int NVML_DEVICE_ARCH_MAXWELL = 3;
inline constexpr unsigned int NVML_DEVICE_ARCH_PASCAL = 4;
inline constexpr unsigned int NVML_DEVICE_ARCH_VOLTA = 5;
inline constexpr unsigned int NVML_DEVICE_ARCH_TURING = 6;
inline constexpr unsigned int NVML_DEVICE_ARCH_AMPERE = 7;
inline constexpr unsigned int NVML_DEVICE_ARCH_ADA = 8;
inline constexpr unsigned int NVML_DEVICE_ARCH_HOPPER = 9;
inline constexpr unsigned int NVML_DEVICE_ARCH_BLACKWELL = 10;
inline constexpr unsigned int NVML_DEVICE_ARCH_DLA = 11;
inline constexpr unsigned int NVML_DEVICE_ARCH_DLA2 = 12;
inline constexpr unsigned int NVML_DEVICE_ARCH_RUBIN = 13;
inline constexpr unsigned int NVML_DEVICE_ARCH_NPU3 = 15;
inline constexpr unsigned int NVML_DEVICE_ARCH_UNKNOWN = 0xffffffffU;

// NVML field power scope IDs (nvmlFieldValue_t::scopeId).
inline constexpr unsigned int NVML_FI_POWER_SCOPE_GPU_ONLY = 0;
inline constexpr unsigned int NVML_FI_POWER_SCOPE_MODULE = 1;
inline constexpr unsigned int NVML_FI_POWER_SCOPE_GPU_BASE = 2;

// ABI invariants. These intentionally test the exact binary layout consumed by
// dynamically loaded NVIDIA drivers.
static_assert(sizeof(nvmlReturn_t) == 4);
static_assert(sizeof(nvmlTemperatureSensors_t) == 4);
static_assert(static_cast<int>(NVML_TEMPERATURE_GPU) == 0);
static_assert(static_cast<int>(NVML_TEMPERATURE_GPU_MAX) == 1);
static_assert(sizeof(nvmlTemperature_v1_t) == 12);
static_assert(TST_NVML_OFFSETOF(nvmlTemperature_v1_t, version) == 0);
static_assert(TST_NVML_OFFSETOF(nvmlTemperature_v1_t, sensorType) == 4);
static_assert(TST_NVML_OFFSETOF(nvmlTemperature_v1_t, temperature) == 8);
static_assert(nvmlTemperature_v1 == 0x0100000CU);
static_assert(sizeof(nvmlMarginTemperature_v1_t) == 8);
static_assert(TST_NVML_OFFSETOF(nvmlMarginTemperature_v1_t, marginTemperature) == 4);
static_assert(nvmlMarginTemperature_v1 == 0x01000008U);
static_assert(sizeof(nvmlFanSpeedInfo_v1_t) == 12);
static_assert(TST_NVML_OFFSETOF(nvmlFanSpeedInfo_v1_t, version) == 0);
static_assert(TST_NVML_OFFSETOF(nvmlFanSpeedInfo_v1_t, fan) == 4);
static_assert(TST_NVML_OFFSETOF(nvmlFanSpeedInfo_v1_t, speed) == 8);
static_assert(nvmlFanSpeedInfo_v1 == 0x0100000CU);
static_assert(sizeof(nvmlFanControlPolicy_t) == 4);
static_assert(NVML_FAN_POLICY_TEMPERATURE_CONTINOUS_SW == 0);
static_assert(NVML_FAN_POLICY_MANUAL == 1);
static_assert(sizeof(nvmlGpuThermalSettings_t) == 64);
static_assert(TST_NVML_OFFSETOF(nvmlGpuThermalSettings_t, count) == 0);
static_assert(TST_NVML_OFFSETOF(nvmlGpuThermalSettings_t, sensor) == 4);
static_assert(sizeof(nvmlGpuThermalSettings_t::sensor[0]) == 20);
static_assert(static_cast<int>(NVML_THERMAL_TARGET_GPU) == 1);
static_assert(static_cast<int>(NVML_THERMAL_TARGET_MEMORY) == 2);
static_assert(static_cast<int>(NVML_THERMAL_TARGET_UNKNOWN) == -1);
static_assert(sizeof(nvmlUtilization_t) == 8);
static_assert(sizeof(nvmlMemory_t) == 24);
static_assert(sizeof(nvmlValueType_t) == 4);
static_assert(static_cast<int>(NVML_VALUE_TYPE_DOUBLE) == 0);
static_assert(static_cast<int>(NVML_VALUE_TYPE_UNSIGNED_INT) == 1);
static_assert(static_cast<int>(NVML_VALUE_TYPE_UNSIGNED_LONG) == 2);
static_assert(static_cast<int>(NVML_VALUE_TYPE_UNSIGNED_LONG_LONG) == 3);
static_assert(static_cast<int>(NVML_VALUE_TYPE_SIGNED_LONG_LONG) == 4);
static_assert(static_cast<int>(NVML_VALUE_TYPE_SIGNED_INT) == 5);
static_assert(static_cast<int>(NVML_VALUE_TYPE_UNSIGNED_SHORT) == 6);
static_assert(sizeof(nvmlValue_t) == 8);
static_assert(sizeof(nvmlFieldValue_t) == 40);
static_assert(TST_NVML_OFFSETOF(nvmlFieldValue_t, fieldId) == 0);
static_assert(TST_NVML_OFFSETOF(nvmlFieldValue_t, scopeId) == 4);
static_assert(TST_NVML_OFFSETOF(nvmlFieldValue_t, timestamp) == 8);
static_assert(TST_NVML_OFFSETOF(nvmlFieldValue_t, latencyUsec) == 16);
static_assert(TST_NVML_OFFSETOF(nvmlFieldValue_t, valueType) == 24);
static_assert(TST_NVML_OFFSETOF(nvmlFieldValue_t, nvmlReturn) == 28);
static_assert(TST_NVML_OFFSETOF(nvmlFieldValue_t, value) == 32);
static_assert(NVML_FI_DEV_MEMORY_TEMP == 82);
static_assert(NVML_FI_DEV_TOTAL_ENERGY_CONSUMPTION == 83);
static_assert(NVML_FI_DEV_POWER_AVERAGE == 185);
static_assert(NVML_FI_DEV_POWER_INSTANT == 186);
static_assert(NVML_FI_DEV_ENERGY == 191);
static_assert(NVML_FI_POWER_SCOPE_GPU_ONLY == 0);
static_assert(NVML_FI_DEV_GPU_TEMP == 308);
static_assert(NVML_CLOCKS_EVENT_REASON_SW_THERMAL_SLOWDOWN == 0x20ULL);
static_assert(NVML_CLOCKS_EVENT_REASON_HW_THERMAL_SLOWDOWN == 0x40ULL);
static_assert(NVML_CLOCKS_EVENT_REASON_HW_POWER_BRAKE == 0x80ULL);
static_assert(NVML_DEVICE_ARCH_ADA == 8);
static_assert(NVML_DEVICE_ARCH_BLACKWELL == 10);
