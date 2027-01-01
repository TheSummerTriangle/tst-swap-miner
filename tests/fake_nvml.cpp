// SPDX-License-Identifier: GPL-3.0-or-later
// Independent fake NVML runtime used to verify dynamic loading and binary ABI.
// Structures and constants below are independently declared from NVIDIA's
// published nvml.h interface and validated with static_assert; this file does
// not include production NVML declarations.
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstring>
#include <cstdlib>
#include <mutex>

namespace {
struct FakeDevice {};
FakeDevice fake_device;

// Optional process-local fixture used by the real CLI setup/diagnostics tests.
bool thermal_available(bool core) {
    const char* mode = std::getenv("TST_FAKE_NVML_THERMALS");
    if (!mode) return true;
    if (std::strcmp(mode, "none") == 0) return false;
    return core || std::strcmp(mode, "core-only") != 0;
}

struct TemperatureV1 {
    unsigned int version;
    int sensorType;
    int temperature;
};
static_assert(sizeof(TemperatureV1) == 12, "nvmlTemperature_v1_t size");
static_assert(offsetof(TemperatureV1, version) == 0, "version offset");
static_assert(offsetof(TemperatureV1, sensorType) == 4, "sensor offset");
static_assert(offsetof(TemperatureV1, temperature) == 8, "temperature offset");

struct MarginTemperature {
    unsigned int version;
    int marginTemperature;
};
static_assert(sizeof(MarginTemperature) == 8, "margin size");
static_assert(offsetof(MarginTemperature, marginTemperature) == 4, "margin offset");

struct ThermalSensor {
    int controller;
    int defaultMinTemp;
    int defaultMaxTemp;
    int currentTemp;
    int target;
};
struct ThermalSettings {
    unsigned int count;
    ThermalSensor sensor[3];
};
static_assert(sizeof(ThermalSensor) == 20, "thermal sensor size");
static_assert(sizeof(ThermalSettings) == 64, "thermal settings size");
static_assert(offsetof(ThermalSettings, count) == 0, "count offset");
static_assert(offsetof(ThermalSettings, sensor) == 4, "sensor offset");

struct FieldValue {
    unsigned int fieldId;
    unsigned int scopeId;
    long long timestamp;
    long long latencyUsec;
    int valueType;
    int nvmlReturn;
    union {
        double dVal;
        int siVal;
        unsigned int uiVal;
        unsigned long ulVal;
        unsigned long long ullVal;
        long long sllVal;
        unsigned short usVal;
    } value;
};
static_assert(sizeof(FieldValue) == 40, "field value size");
static_assert(offsetof(FieldValue, fieldId) == 0, "fieldId offset");
static_assert(offsetof(FieldValue, scopeId) == 4, "scope offset");
static_assert(offsetof(FieldValue, timestamp) == 8, "timestamp offset");
static_assert(offsetof(FieldValue, latencyUsec) == 16, "latency offset");
static_assert(offsetof(FieldValue, valueType) == 24, "valueType offset");
static_assert(offsetof(FieldValue, nvmlReturn) == 28, "return offset");
static_assert(offsetof(FieldValue, value) == 32, "value offset");

struct Utilization { unsigned int gpu, memory; };
struct Memory { unsigned long long total, free, used; };
struct FanSpeedInfo {
    unsigned int version;
    unsigned int fan;
    unsigned int speed;
};
static_assert(sizeof(FanSpeedInfo) == 12, "fan speed info size");
static_assert(offsetof(FanSpeedInfo, version) == 0, "fan version offset");
static_assert(offsetof(FanSpeedInfo, fan) == 4, "fan index offset");
static_assert(offsetof(FanSpeedInfo, speed) == 8, "fan speed offset");

constexpr int SUCCESS = 0;
constexpr int INVALID_ARGUMENT = 2;
constexpr int NOT_SUPPORTED = 3;
constexpr int NO_PERMISSION = 4;
constexpr int TIMEOUT = 10;
constexpr int GPU_IS_LOST = 15;
constexpr int ARGUMENT_VERSION_MISMATCH = 25;
constexpr int NOT_READY = 27;
constexpr unsigned int temperature_v1_version = 12U | (1U << 24U); // 0x0100000C
constexpr unsigned int margin_v1_version = 8U | (1U << 24U);       // 0x01000008
constexpr unsigned int fan_v1_version = 12U | (1U << 24U);         // 0x0100000C
constexpr unsigned int MAX_FAKE_FANS = 32;
static_assert(temperature_v1_version == 0x0100000CU);
static_assert(margin_v1_version == 0x01000008U);
static_assert(fan_v1_version == 0x0100000CU);

int core_temp = 58;
int hotspot_temp = 72;
int memory_temp = 68;
unsigned int power_mw = 340000;
unsigned int power_instant_mw = 343800;
unsigned int power_average_mw = 339700;
int power_usage_supported = 1;
int power_fields_supported = 1;
unsigned int power_scope_required = 0;
long long field_timestamp_override = -1; // -1 = current wall clock, 0 = unknown, >0 = fixed
long long field_latency_us = 120;
std::atomic<unsigned long long> energy_mj{123456};
std::atomic<unsigned long long> energy_field_mj{123456};
std::atomic<unsigned long long> energy_increment{0};
int energy_field_supported = 1;
int handle_available = 1;
int handle_error = 6; // NVML_ERROR_NOT_FOUND
int compute_major = 8;
int compute_minor = 6;
int energy_supported = 1;
int temperature_v_supported = 1;
int thermal_settings_supported = 1;
int field_values_supported = 1;
int margin_supported = 1;
int margin_value = 13;
int legacy_temperature_supported = 1;
unsigned long long throttle_reasons = 0;
unsigned int power_limit_mw = 350000;
unsigned int enforced_limit_mw = 345000;
unsigned int architecture = 8; // Ada
std::atomic<int> device_lost{0};
int version_reject = 0;
std::atomic<unsigned int> temperature_v_calls{0};
std::atomic<unsigned int> thermal_settings_calls{0};
std::atomic<unsigned int> field_calls{0};
std::atomic<unsigned int> total_energy_calls{0};
std::atomic<int> init_calls{0};
std::atomic<int> shutdown_calls{0};
char uuid_buffer[96] = "GPU-FAKE-0001";
char driver_version_buffer[64] = "560.35.03";
unsigned int field_failure_ids[32] = {};
int field_failure_codes[32] = {};
unsigned int field_failure_count = 0;

unsigned int fan_speed = 75;
unsigned int num_fans = 2;
int fan_speed_supported = 1;
int num_fans_supported = 1;
int fan_v2_supported = 1;
int fan_rpm_supported = 1;
int fan_target_supported = 1;
int fan_policy_supported = 1;
int fan_rpm_version_reject = 0;
int fan_speed_error = 0;
int num_fans_error = 0;
unsigned int fan_percent[MAX_FAKE_FANS] = {};
unsigned int fan_rpm[MAX_FAKE_FANS] = {};
unsigned int fan_target[MAX_FAKE_FANS] = {};
unsigned int fan_policy[MAX_FAKE_FANS] = {};
int fan_v2_error[MAX_FAKE_FANS] = {};
int fan_rpm_error[MAX_FAKE_FANS] = {};
int fan_target_error[MAX_FAKE_FANS] = {};
int fan_policy_error[MAX_FAKE_FANS] = {};
std::atomic<unsigned int> fan_speed_calls{0};
std::atomic<unsigned int> num_fans_calls{0};
std::atomic<unsigned int> fan_v2_calls{0};
std::atomic<unsigned int> fan_rpm_calls{0};
std::atomic<unsigned int> fan_target_calls{0};
std::atomic<unsigned int> fan_policy_calls{0};
std::recursive_mutex fake_mutex;
#define FAKE_LOCK std::lock_guard<std::recursive_mutex> fake_guard(fake_mutex)

int field_failure(unsigned int id) {
    for (unsigned int i = 0; i < field_failure_count; ++i)
        if (field_failure_ids[i] == id) return field_failure_codes[i];
    return SUCCESS;
}

} // namespace

extern "C" {
void tst_fake_nvml_reset() {
    FAKE_LOCK;
    core_temp = 58;
    hotspot_temp = 72;
    memory_temp = 68;
    power_mw = 340000;
    power_instant_mw = 343800;
    power_average_mw = 339700;
    power_usage_supported = 1;
    power_fields_supported = 1;
    power_scope_required = 0;
    field_timestamp_override = -1;
    field_latency_us = 120;
    energy_mj.store(123456);
    energy_field_mj.store(123456);
    energy_increment.store(0);
    energy_supported = 1;
    energy_field_supported = 1;
    handle_available = 1;
    handle_error = 6;
    compute_major = 8;
    compute_minor = 6;
    temperature_v_supported = 1;
    thermal_settings_supported = 1;
    field_values_supported = 1;
    margin_supported = 1;
    margin_value = 13;
    legacy_temperature_supported = 1;
    throttle_reasons = 0;
    power_limit_mw = 350000;
    enforced_limit_mw = 345000;
    architecture = 8;
    device_lost.store(0);
    version_reject = 0;
    temperature_v_calls.store(0);
    thermal_settings_calls.store(0);
    field_calls.store(0);
    total_energy_calls.store(0);
    init_calls.store(0);
    shutdown_calls.store(0);
    field_failure_count = 0;
    std::strcpy(uuid_buffer, "GPU-FAKE-0001");
    std::strcpy(driver_version_buffer, "560.35.03");
    fan_speed = 75;
    num_fans = 2;
    fan_speed_supported = 1;
    num_fans_supported = 1;
    fan_v2_supported = 1;
    fan_rpm_supported = 1;
    fan_target_supported = 1;
    fan_policy_supported = 1;
    fan_rpm_version_reject = 0;
    fan_speed_error = 0;
    num_fans_error = 0;
    for (unsigned int i = 0; i < MAX_FAKE_FANS; ++i) {
        fan_percent[i] = i == 0 ? 75U : 70U;
        fan_rpm[i] = i == 0 ? 2140U : 2100U;
        fan_target[i] = 80U;
        fan_policy[i] = 0U;
        fan_v2_error[i] = 0;
        fan_rpm_error[i] = 0;
        fan_target_error[i] = 0;
        fan_policy_error[i] = 0;
    }
    fan_speed_calls.store(0);
    num_fans_calls.store(0);
    fan_v2_calls.store(0);
    fan_rpm_calls.store(0);
    fan_target_calls.store(0);
    fan_policy_calls.store(0);
}
void tst_fake_nvml_set_core_temp(int value) { FAKE_LOCK; core_temp = value; }
void tst_fake_nvml_set_hotspot_temp(int value) { FAKE_LOCK; hotspot_temp = value; }
void tst_fake_nvml_set_memory_temp(int value) { FAKE_LOCK; memory_temp = value; }
void tst_fake_nvml_set_power_mw(unsigned int value) { FAKE_LOCK; power_mw = value; }
void tst_fake_nvml_set_power_usage_mw(unsigned int value) { FAKE_LOCK; power_mw = value; }
void tst_fake_nvml_set_power_instant_mw(unsigned int value) { FAKE_LOCK; power_instant_mw = value; }
void tst_fake_nvml_set_power_average_mw(unsigned int value) { FAKE_LOCK; power_average_mw = value; }
void tst_fake_nvml_set_power_usage_supported(int value) { FAKE_LOCK; power_usage_supported = value; }
void tst_fake_nvml_set_power_fields_supported(int value) { FAKE_LOCK; power_fields_supported = value; }
void tst_fake_nvml_set_field_timestamp_us(long long value) { FAKE_LOCK; field_timestamp_override = value; }
void tst_fake_nvml_set_field_latency_us(long long value) { FAKE_LOCK; field_latency_us = value; }
void tst_fake_nvml_set_power_scope_required(unsigned int scope) { FAKE_LOCK; power_scope_required = scope; }
void tst_fake_nvml_set_compute_capability(int major, int minor) { FAKE_LOCK; compute_major = major; compute_minor = minor; }
void tst_fake_nvml_set_energy_field_mj(unsigned long long value) { FAKE_LOCK; energy_field_mj.store(value); }
void tst_fake_nvml_set_energy_field_supported(int value) { FAKE_LOCK; energy_field_supported = value; }
void tst_fake_nvml_set_handle_available(int value) { FAKE_LOCK; handle_available = value; }
void tst_fake_nvml_set_handle_error(int value) { FAKE_LOCK; handle_error = value; }
void tst_fake_nvml_set_energy_mj(unsigned long long value) { FAKE_LOCK; energy_mj.store(value); }
void tst_fake_nvml_set_energy_increment(unsigned long long value) { FAKE_LOCK; energy_increment.store(value); }
void tst_fake_nvml_set_energy_supported(int value) { FAKE_LOCK; energy_supported = value; }
void tst_fake_nvml_set_temperature_v_supported(int value) { FAKE_LOCK; temperature_v_supported = value; }
void tst_fake_nvml_set_thermal_settings_supported(int value) { FAKE_LOCK; thermal_settings_supported = value; }
void tst_fake_nvml_set_field_values_supported(int value) { FAKE_LOCK; field_values_supported = value; }
void tst_fake_nvml_set_field_failure(unsigned int field_id, int rc) {
    FAKE_LOCK;
    for (unsigned int i = 0; i < field_failure_count; ++i)
        if (field_failure_ids[i] == field_id) { field_failure_codes[i] = rc; return; }
    if (field_failure_count < 32) {
        field_failure_ids[field_failure_count] = field_id;
        field_failure_codes[field_failure_count] = rc;
        ++field_failure_count;
    }
}
void tst_fake_nvml_set_margin_supported(int value) { FAKE_LOCK; margin_supported = value; }
void tst_fake_nvml_set_margin(int value) { FAKE_LOCK; margin_value = value; }
void tst_fake_nvml_set_throttle_reasons(unsigned long long value) { FAKE_LOCK; throttle_reasons = value; }
void tst_fake_nvml_set_power_limits(unsigned int limit_mw, unsigned int enforced_mw) {
    FAKE_LOCK;
    power_limit_mw = limit_mw;
    enforced_limit_mw = enforced_mw;
}
void tst_fake_nvml_set_architecture(unsigned int value) { FAKE_LOCK; architecture = value; }
void tst_fake_nvml_set_device_lost(int value) { FAKE_LOCK; device_lost.store(value); }
void tst_fake_nvml_set_version_reject(int value) { FAKE_LOCK; version_reject = value; }
void tst_fake_nvml_set_legacy_temperature_supported(int value) { FAKE_LOCK; legacy_temperature_supported = value; }
void tst_fake_nvml_set_uuid(const char* value) {
    FAKE_LOCK;
    if (!value) return;
    std::strncpy(uuid_buffer, value, sizeof(uuid_buffer) - 1);
    uuid_buffer[sizeof(uuid_buffer) - 1] = '\0';
}
void tst_fake_nvml_set_driver_version(const char* value) {
    FAKE_LOCK;
    if (!value) return;
    std::strncpy(driver_version_buffer, value, sizeof(driver_version_buffer) - 1);
    driver_version_buffer[sizeof(driver_version_buffer) - 1] = '\0';
}
void tst_fake_nvml_set_fan_speed(unsigned int value) { FAKE_LOCK; fan_speed = value; }
void tst_fake_nvml_set_fan_count(unsigned int value) { FAKE_LOCK; num_fans = value; }
void tst_fake_nvml_set_fan_speed_supported(int value) { FAKE_LOCK; fan_speed_supported = value; }
void tst_fake_nvml_set_num_fans_supported(int value) { FAKE_LOCK; num_fans_supported = value; }
void tst_fake_nvml_set_fan_v2_supported(int value) { FAKE_LOCK; fan_v2_supported = value; }
void tst_fake_nvml_set_fan_rpm_supported(int value) { FAKE_LOCK; fan_rpm_supported = value; }
void tst_fake_nvml_set_fan_target_supported(int value) { FAKE_LOCK; fan_target_supported = value; }
void tst_fake_nvml_set_fan_policy_supported(int value) { FAKE_LOCK; fan_policy_supported = value; }
void tst_fake_nvml_set_fan_rpm_version_reject(int value) { FAKE_LOCK; fan_rpm_version_reject = value; }
void tst_fake_nvml_set_fan_speed_error(int value) { FAKE_LOCK; fan_speed_error = value; }
void tst_fake_nvml_set_num_fans_error(int value) { FAKE_LOCK; num_fans_error = value; }
void tst_fake_nvml_set_fan_values(unsigned int index, unsigned int percent, unsigned int rpm,
                                  unsigned int target, unsigned int policy) {
    FAKE_LOCK;
    if (index >= MAX_FAKE_FANS) return;
    fan_percent[index] = percent;
    fan_rpm[index] = rpm;
    fan_target[index] = target;
    fan_policy[index] = policy;
}
void tst_fake_nvml_set_fan_percent(unsigned int index, unsigned int value) {
    FAKE_LOCK; if (index < MAX_FAKE_FANS) fan_percent[index] = value;
}
void tst_fake_nvml_set_fan_rpm(unsigned int index, unsigned int value) {
    FAKE_LOCK; if (index < MAX_FAKE_FANS) fan_rpm[index] = value;
}
void tst_fake_nvml_set_fan_target(unsigned int index, unsigned int value) {
    FAKE_LOCK; if (index < MAX_FAKE_FANS) fan_target[index] = value;
}
void tst_fake_nvml_set_fan_policy(unsigned int index, unsigned int value) {
    FAKE_LOCK; if (index < MAX_FAKE_FANS) fan_policy[index] = value;
}
void tst_fake_nvml_set_fan_v2_error(unsigned int index, int value) {
    FAKE_LOCK; if (index < MAX_FAKE_FANS) fan_v2_error[index] = value;
}
void tst_fake_nvml_set_fan_rpm_error(unsigned int index, int value) {
    FAKE_LOCK; if (index < MAX_FAKE_FANS) fan_rpm_error[index] = value;
}
void tst_fake_nvml_set_fan_target_error(unsigned int index, int value) {
    FAKE_LOCK; if (index < MAX_FAKE_FANS) fan_target_error[index] = value;
}
void tst_fake_nvml_set_fan_policy_error(unsigned int index, int value) {
    FAKE_LOCK; if (index < MAX_FAKE_FANS) fan_policy_error[index] = value;
}
unsigned int tst_fake_nvml_fan_speed_calls() { FAKE_LOCK; return fan_speed_calls.load(); }
unsigned int tst_fake_nvml_num_fans_calls() { FAKE_LOCK; return num_fans_calls.load(); }
unsigned int tst_fake_nvml_fan_v2_calls() { FAKE_LOCK; return fan_v2_calls.load(); }
unsigned int tst_fake_nvml_fan_rpm_calls() { FAKE_LOCK; return fan_rpm_calls.load(); }
unsigned int tst_fake_nvml_fan_target_calls() { FAKE_LOCK; return fan_target_calls.load(); }
unsigned int tst_fake_nvml_fan_policy_calls() { FAKE_LOCK; return fan_policy_calls.load(); }
unsigned int tst_fake_nvml_temperature_v_calls() { FAKE_LOCK; return temperature_v_calls.load(); }
unsigned int tst_fake_nvml_thermal_settings_calls() { FAKE_LOCK; return thermal_settings_calls.load(); }
unsigned int tst_fake_nvml_field_calls() { FAKE_LOCK; return field_calls.load(); }
unsigned int tst_fake_nvml_total_energy_calls() { FAKE_LOCK; return total_energy_calls.load(); }
int tst_fake_nvml_init_calls() { FAKE_LOCK; return init_calls.load(); }
int tst_fake_nvml_shutdown_calls() { FAKE_LOCK; return shutdown_calls.load(); }

int nvmlInit_v2() { FAKE_LOCK; ++init_calls; return SUCCESS; }
#ifndef FAKE_NVML_NO_SHUTDOWN
int nvmlShutdown() { FAKE_LOCK; ++shutdown_calls; return SUCCESS; }
#endif
int nvmlSystemGetDriverVersion(char* version, unsigned int length) {
    FAKE_LOCK;
    if (!version || !length) return 2;
    // Lets a CLI test present a specific driver without a control-API host.
    const char* simulated = std::getenv("TST_FAKE_NVML_DRIVER_VERSION");
    std::strncpy(version, simulated ? simulated : driver_version_buffer, length - 1);
    version[length - 1] = '\0';
    return SUCCESS;
}
int nvmlSystemGetNVMLVersion(char* version, unsigned int length) {
    FAKE_LOCK;
    if (!version || !length) return 2;
    std::strncpy(version, "12.6", length - 1);
    version[length - 1] = '\0';
    return SUCCESS;
}
int nvmlDeviceGetCount_v2(unsigned int* count) {
    FAKE_LOCK;
    if (!count) return 2;
    *count = 1;
    return SUCCESS;
}
int nvmlDeviceGetHandleByPciBusId_v2(const char* pci, void** device) {
    FAKE_LOCK;
    if (!device) return 2;
    const char* expected_pci = std::getenv("TST_FAKE_NVML_PCI");
    if (expected_pci && (!pci || std::strcmp(expected_pci, pci) != 0)) return 6;
    if (!handle_available) {
        *device = nullptr;
        return handle_error;
    }
    *device = &fake_device;
    return SUCCESS;
}
int nvmlDeviceGetHandleByPciBusId(const char* pci, void** device) {
    FAKE_LOCK;
    return nvmlDeviceGetHandleByPciBusId_v2(pci, device);
}
int nvmlDeviceGetHandleByIndex_v2(unsigned int index, void** device) {
    FAKE_LOCK;
    if (index != 0 || !device || !handle_available) return handle_error;
    *device = &fake_device;
    return SUCCESS;
}
int nvmlDeviceGetName(void*, char* name, unsigned int length) {
    FAKE_LOCK;
    if (!name || !length) return 2;
    std::strncpy(name, "Fake RTX 3080", length - 1);
    name[length - 1] = '\0';
    return SUCCESS;
}
int nvmlDeviceGetUUID(void*, char* uuid, unsigned int length) {
    FAKE_LOCK;
    if (!uuid || !length) return 2;
    std::strncpy(uuid, uuid_buffer, length - 1);
    uuid[length - 1] = '\0';
    return SUCCESS;
}
int nvmlDeviceGetBoardPartNumber(void*, char* value, unsigned int length) {
    FAKE_LOCK;
    if (!value || !length) return 2;
    std::strncpy(value, "FAKE-PN", length - 1);
    value[length - 1] = '\0';
    return SUCCESS;
}
int nvmlDeviceGetBoardId(void*, unsigned int* id) { FAKE_LOCK; if (!id) return 2; *id = 1; return SUCCESS; }
int nvmlDeviceGetArchitecture(void*, unsigned int* value) {
    FAKE_LOCK;
    if (!value) return 2;
    *value = architecture;
    return SUCCESS;
}
int nvmlDeviceGetCudaComputeCapability(void*, int* major, int* minor) {
    FAKE_LOCK;
    if (!major || !minor) return 2;
    *major = compute_major;
    *minor = compute_minor;
    return SUCCESS;
}
int nvmlDeviceGetTemperature(void*, int sensor, unsigned int* temp) {
    FAKE_LOCK;
    if (!temp) return 2;
    if (device_lost.load()) return GPU_IS_LOST;
    if (!legacy_temperature_supported || !thermal_available(sensor == 0)) return NOT_SUPPORTED;
    if (sensor == 0) *temp = static_cast<unsigned int>(core_temp);
    else if (sensor == 1) *temp = static_cast<unsigned int>(hotspot_temp);
    else return NOT_SUPPORTED;
    return SUCCESS;
}
#ifndef FAKE_NVML_PARTIAL
int nvmlDeviceGetTemperatureV(void*, TemperatureV1* temperature) {
    FAKE_LOCK;
    ++temperature_v_calls;
    if (!temperature) return 2;
    if (device_lost.load()) return GPU_IS_LOST;
    if (!temperature_v_supported || !thermal_available(temperature->sensorType == 0)) return NOT_SUPPORTED;
    if (version_reject || temperature->version != temperature_v1_version)
        return ARGUMENT_VERSION_MISMATCH;
    if (temperature->sensorType == 0) temperature->temperature = core_temp;
    else if (temperature->sensorType == 1) temperature->temperature = hotspot_temp;
    else return NOT_SUPPORTED;
    return SUCCESS;
}
int nvmlDeviceGetThermalSettings(void*, unsigned int, ThermalSettings* settings) {
    FAKE_LOCK;
    ++thermal_settings_calls;
    if (!settings) return 2;
    if (device_lost.load()) return GPU_IS_LOST;
    if (!thermal_settings_supported || !thermal_available(false)) return NOT_SUPPORTED;
    std::memset(settings, 0, sizeof(*settings));
    settings->count = 3;
    settings->sensor[0].controller = 1;
    settings->sensor[0].currentTemp = core_temp;
    settings->sensor[0].target = 1;
    settings->sensor[1].controller = 1;
    settings->sensor[1].currentTemp = memory_temp;
    settings->sensor[1].target = 2;
    settings->sensor[2].controller = 1;
    settings->sensor[2].currentTemp = 45;
    settings->sensor[2].target = 8;
    return SUCCESS;
}
int nvmlDeviceGetFieldValues(void*, int count, FieldValue* values) {
    FAKE_LOCK;
    ++field_calls;
    if (!values || count < 0) return 2;
    if (device_lost.load()) return GPU_IS_LOST;
    if (!field_values_supported) return NOT_SUPPORTED;
    const long long auto_timestamp = std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    for (int i = 0; i < count; ++i) {
        auto& field = values[i];
        field.timestamp = field_timestamp_override >= 0 ? field_timestamp_override : auto_timestamp;
        field.latencyUsec = field_latency_us;
        const int failure = field_failure(field.fieldId);
        if (failure != SUCCESS) {
            field.nvmlReturn = failure;
            continue;
        }
        field.nvmlReturn = SUCCESS;
        switch (field.fieldId) {
        case 82: // NVML_FI_DEV_MEMORY_TEMP
            if (!thermal_available(false)) { field.nvmlReturn = NOT_SUPPORTED; break; }
            field.valueType = 5; // SIGNED_INT
            field.value.siVal = memory_temp;
            break;
        case 185: // NVML_FI_DEV_POWER_AVERAGE (mW, 1s average, GPU scope 0)
            if (!power_fields_supported || field.scopeId != power_scope_required) {
                field.nvmlReturn = NOT_SUPPORTED;
                break;
            }
            field.valueType = 1; // UNSIGNED_INT
            field.value.uiVal = power_average_mw;
            break;
        case 186: // NVML_FI_DEV_POWER_INSTANT (mW, GPU scope 0)
            if (!power_fields_supported || field.scopeId != power_scope_required) {
                field.nvmlReturn = NOT_SUPPORTED;
                break;
            }
            field.valueType = 1; // UNSIGNED_INT
            field.value.uiVal = power_instant_mw;
            break;
        case 308: // NVML_FI_DEV_GPU_TEMP
            if (!thermal_available(true)) { field.nvmlReturn = NOT_SUPPORTED; break; }
            field.valueType = 0; // DOUBLE
            field.value.dVal = static_cast<double>(core_temp);
            break;
        case 193: // SHUTDOWN_TLIMIT
            field.valueType = 1; // UNSIGNED_INT
            field.value.uiVal = 90;
            break;
        case 194: // SLOWDOWN_TLIMIT
            field.valueType = 1;
            field.value.uiVal = 85;
            break;
        case 195: // MEM_MAX_TLIMIT
            field.valueType = 1;
            field.value.uiVal = 95;
            break;
        case 196: // GPU_MAX_TLIMIT
            field.valueType = 1;
            field.value.uiVal = 88;
            break;
        case 191: // NVML_FI_DEV_ENERGY
            if (!energy_field_supported) {
                field.nvmlReturn = NOT_SUPPORTED;
                break;
            }
            field.valueType = 3; // ULL
            field.value.ullVal = energy_field_mj.load();
            break;
        default:
            field.nvmlReturn = NOT_SUPPORTED;
            break;
        }
    }
    return SUCCESS;
}

int nvmlDeviceGetMarginTemperature(void*, MarginTemperature* margin) {
    FAKE_LOCK;
    if (!margin) return 2;
    if (device_lost.load()) return GPU_IS_LOST;
    if (!margin_supported) return NOT_SUPPORTED;
    if (margin->version != margin_v1_version) return ARGUMENT_VERSION_MISMATCH;
    margin->marginTemperature = margin_value;
    return SUCCESS;
}
int nvmlDeviceGetTemperatureThreshold(void*, int type, unsigned int* temp) {
    FAKE_LOCK;
    if (!temp) return 2;
    if (device_lost.load()) return GPU_IS_LOST;
    switch (type) {
    case 0: *temp = 91; return SUCCESS;
    case 1: *temp = 86; return SUCCESS;
    case 2: *temp = 96; return SUCCESS;
    case 3: *temp = 89; return SUCCESS;
    default: return NOT_SUPPORTED;
    }
}
#endif
int nvmlDeviceGetPowerUsage(void*, unsigned int* power) {
    FAKE_LOCK;
    if (!power) return 2;
    if (device_lost.load()) return GPU_IS_LOST;
    if (!power_usage_supported) return NOT_SUPPORTED;
    *power = power_mw;
    return SUCCESS;
}
int nvmlDeviceGetTotalEnergyConsumption(void*, unsigned long long* energy) {
    FAKE_LOCK;
    ++total_energy_calls;
    if (!energy) return 2;
    if (device_lost.load()) return GPU_IS_LOST;
    if (!energy_supported) return NOT_SUPPORTED;
    const auto increment = energy_increment.load();
    if (increment) energy_mj.fetch_add(increment);
    *energy = energy_mj.load();
    return SUCCESS;
}
int nvmlDeviceGetPowerManagementLimit(void*, unsigned int* limit) {
    FAKE_LOCK;
    if (!limit) return 2;
    *limit = power_limit_mw;
    return SUCCESS;
}
int nvmlDeviceGetEnforcedPowerLimit(void*, unsigned int* limit) {
    FAKE_LOCK;
    if (!limit) return 2;
    *limit = enforced_limit_mw;
    return SUCCESS;
}
int nvmlDeviceGetPowerManagementDefaultLimit(void*, unsigned int* limit) {
    FAKE_LOCK;
    if (!limit) return 2;
    *limit = power_limit_mw;
    return SUCCESS;
}
int nvmlDeviceGetPowerManagementLimitConstraints(void*, unsigned int* lo, unsigned int* hi) {
    FAKE_LOCK;
    if (!lo || !hi) return 2;
    *lo = 100000;
    *hi = 400000;
    return SUCCESS;
}
int nvmlDeviceGetCurrentClocksThrottleReasons(void*, unsigned long long* reasons) {
    FAKE_LOCK;
    if (!reasons) return 2;
    *reasons = throttle_reasons;
    return SUCCESS;
}
int nvmlDeviceGetSupportedClocksThrottleReasons(void*, unsigned long long* reasons) {
    FAKE_LOCK;
    if (!reasons) return 2;
    *reasons = 0x7ffULL;
    return SUCCESS;
}
int nvmlDeviceGetClockInfo(void*, unsigned int type, unsigned int* value) {
    FAKE_LOCK;
    if (!value) return 2;
    *value = type == 2 ? 9500 : 1900;
    return SUCCESS;
}
int nvmlDeviceGetMemoryInfo(void*, Memory* memory) {
    FAKE_LOCK;
    if (!memory) return 2;
    memory->total = 12ULL * 1024 * 1024 * 1024;
    memory->free = 4ULL * 1024 * 1024 * 1024;
    memory->used = 8ULL * 1024 * 1024 * 1024;
    return SUCCESS;
}
int nvmlDeviceGetUtilizationRates(void*, Utilization* utilization) {
    FAKE_LOCK;
    if (!utilization) return 2;
    utilization->gpu = 99;
    utilization->memory = 50;
    return SUCCESS;
}
#ifndef FAKE_NVML_NO_FAN_SYMBOLS
int nvmlDeviceGetFanSpeed(void*, unsigned int* speed) {
    FAKE_LOCK;
    ++fan_speed_calls;
    if (!speed) return INVALID_ARGUMENT;
    if (device_lost.load()) return GPU_IS_LOST;
    if (!fan_speed_supported) return NOT_SUPPORTED;
    if (fan_speed_error) return fan_speed_error;
    *speed = fan_speed;
    return SUCCESS;
}
int nvmlDeviceGetNumFans(void*, unsigned int* count) {
    FAKE_LOCK;
    ++num_fans_calls;
    if (!count) return INVALID_ARGUMENT;
    if (device_lost.load()) return GPU_IS_LOST;
    if (!num_fans_supported) return NOT_SUPPORTED;
    if (num_fans_error) return num_fans_error;
    *count = num_fans;
    return SUCCESS;
}
int nvmlDeviceGetFanSpeed_v2(void*, unsigned int fan, unsigned int* speed) {
    FAKE_LOCK;
    ++fan_v2_calls;
    if (!speed) return INVALID_ARGUMENT;
    if (device_lost.load()) return GPU_IS_LOST;
    if (!fan_v2_supported) return NOT_SUPPORTED;
    if (fan >= num_fans || fan >= MAX_FAKE_FANS) return INVALID_ARGUMENT;
    if (fan_v2_error[fan]) return fan_v2_error[fan];
    *speed = fan_percent[fan];
    return SUCCESS;
}
int nvmlDeviceGetFanSpeedRPM(void*, FanSpeedInfo* fanSpeed) {
    FAKE_LOCK;
    ++fan_rpm_calls;
    if (!fanSpeed) return INVALID_ARGUMENT;
    if (device_lost.load()) return GPU_IS_LOST;
    if (!fan_rpm_supported) return NOT_SUPPORTED;
    if (fan_rpm_version_reject || fanSpeed->version != fan_v1_version)
        return ARGUMENT_VERSION_MISMATCH;
    if (fanSpeed->fan >= num_fans || fanSpeed->fan >= MAX_FAKE_FANS)
        return INVALID_ARGUMENT;
    if (fan_rpm_error[fanSpeed->fan]) return fan_rpm_error[fanSpeed->fan];
    fanSpeed->speed = fan_rpm[fanSpeed->fan];
    return SUCCESS;
}
int nvmlDeviceGetTargetFanSpeed(void*, unsigned int fan, unsigned int* speed) {
    FAKE_LOCK;
    ++fan_target_calls;
    if (!speed) return INVALID_ARGUMENT;
    if (device_lost.load()) return GPU_IS_LOST;
    if (!fan_target_supported) return NOT_SUPPORTED;
    if (fan >= num_fans || fan >= MAX_FAKE_FANS) return INVALID_ARGUMENT;
    if (fan_target_error[fan]) return fan_target_error[fan];
    *speed = fan_target[fan];
    return SUCCESS;
}
int nvmlDeviceGetFanControlPolicy_v2(void*, unsigned int fan, unsigned int* policy) {
    FAKE_LOCK;
    ++fan_policy_calls;
    if (!policy) return INVALID_ARGUMENT;
    if (device_lost.load()) return GPU_IS_LOST;
    if (!fan_policy_supported) return NOT_SUPPORTED;
    if (fan >= num_fans || fan >= MAX_FAKE_FANS) return INVALID_ARGUMENT;
    if (fan_policy_error[fan]) return fan_policy_error[fan];
    *policy = fan_policy[fan];
    return SUCCESS;
}
#endif
} // extern "C"
