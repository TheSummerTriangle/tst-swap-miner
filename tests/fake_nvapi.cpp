// SPDX-License-Identifier: GPL-3.0-or-later
// Independent fake NVAPI runtime used by isolated provider tests.
#include "fake_nvapi_control.h"
#include "nvapi_abi.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>

using namespace tst::aurel::nvapi;

// Deterministic identity marker used only by the synthetic installer fixture.
extern "C" const char tst_fake_nvapi_driver_version[] = "595.99.02";

namespace {
constexpr unsigned kMaxFakeGpus = 8;
struct FakeGpu {
    unsigned bus = 0x0A;
    unsigned slot = 0;
    unsigned raw_device = 0x220A10DEu;
    unsigned subsystem = 0x48683842u;
    unsigned revision = 0xA1;
    unsigned extended = 0x220A;
    unsigned architecture = kArchitectureAmpere;
    unsigned implementation = kImplementationGa102;
};
struct FakeState {
    int gpu_count = 1;
    std::array<FakeGpu, kMaxFakeGpus> gpus{};
    int initialize_status = 0;
    int enumeration_status = 0;
    int sensors_status = 0;
    int sensor_bit_limit = 10;
    int mask_probe_fail_status = static_cast<int>(Status::Error);
    std::array<std::int32_t, kThermalSensorTemperatureCount> raw{};
    bool returned_mask_override = false;
    unsigned returned_mask = 0;
    int sensors_fail_remaining = 0;
    int sensors_fail_status = 0;
    bool invalidate_pending = false;
    bool reorder = false;
    unsigned missing_interface = 0;
    unsigned generation = 0;
    unsigned init_calls = 0;
    unsigned unload_calls = 0;
    unsigned enum_calls = 0;
    unsigned sensor_calls = 0;
};
FakeState state;

FakeState& reset_state() {
    state = FakeState{};
    state.raw[1] = 9088;
    state.raw[9] = 9216;
    return state;
}
struct ResetAtStartup {
    ResetAtStartup() {
        reset_state();
        if (const char* bus = std::getenv("TST_FAKE_NVAPI_BUS"))
            state.gpus[0].bus = static_cast<unsigned>(std::strtoul(bus, nullptr, 0));
        if (std::getenv("TST_FAKE_NVAPI_UNSUPPORTED"))
            state.gpus[0].architecture = kArchitectureAda;
    }
} reset_at_startup;

FakeGpu& gpu_at(unsigned index) {
    return state.gpus[index % kMaxFakeGpus];
}

NvPhysicalGpuHandle handle_for(unsigned index) {
    return reinterpret_cast<NvPhysicalGpuHandle>(
        static_cast<std::uintptr_t>(0x1000u + state.generation * 0x100u + index * 0x10u));
}

bool valid_handle(NvPhysicalGpuHandle handle, unsigned& index) {
    for (int i = 0; i < state.gpu_count && i < static_cast<int>(kMaxFakeGpus); ++i) {
        if (handle == handle_for(static_cast<unsigned>(i))) {
            index = static_cast<unsigned>(i);
            return true;
        }
    }
    return false;
}

Status fake_initialize() {
    ++state.init_calls;
    return static_cast<Status>(state.initialize_status);
}
Status fake_unload() {
    ++state.unload_calls;
    return Status::Ok;
}
Status fake_enum(NvPhysicalGpuHandle* handles, NvU32* count) {
    ++state.enum_calls;
    if (!handles || !count) return Status::InvalidArgument;
    const auto status = static_cast<Status>(state.enumeration_status);
    if (status != Status::Ok) return status;
    const unsigned n = static_cast<unsigned>(
        std::max(0, std::min(state.gpu_count, static_cast<int>(kMaxFakeGpus))));
    for (unsigned i = 0; i < n; ++i) {
        const unsigned slot = state.reorder ? (n - 1 - i) : i;
        handles[i] = handle_for(slot);
    }
    *count = n;
    return Status::Ok;
}
Status fake_name(NvPhysicalGpuHandle handle, char* name) {
    unsigned index = 0;
    if (!valid_handle(handle, index)) return Status::InvalidHandle;
    if (!name) return Status::InvalidArgument;
    std::snprintf(name, kShortStringMax, "NVIDIA GeForce RTX 3080");
    return Status::Ok;
}
Status fake_bus(NvPhysicalGpuHandle handle, NvU32* bus) {
    unsigned index = 0;
    if (!bus) return Status::InvalidArgument;
    if (!valid_handle(handle, index)) return Status::InvalidHandle;
    *bus = gpu_at(index).bus;
    return Status::Ok;
}
Status fake_slot(NvPhysicalGpuHandle handle, NvU32* slot) {
    unsigned index = 0;
    if (!slot) return Status::InvalidArgument;
    if (!valid_handle(handle, index)) return Status::InvalidHandle;
    *slot = gpu_at(index).slot;
    return Status::Ok;
}
Status fake_pci(NvPhysicalGpuHandle handle, NvU32* device, NvU32* subsystem,
                NvU32* revision, NvU32* extended) {
    unsigned index = 0;
    if (!device || !subsystem || !revision || !extended) return Status::InvalidArgument;
    if (!valid_handle(handle, index)) return Status::InvalidHandle;
    const auto& gpu = gpu_at(index);
    *device = gpu.raw_device;
    *subsystem = gpu.subsystem;
    *revision = gpu.revision;
    *extended = gpu.extended;
    return Status::Ok;
}
Status fake_arch(NvPhysicalGpuHandle handle, NvGpuArchInfo* info) {
    unsigned index = 0;
    if (!info) return Status::InvalidArgument;
    if (info->version != kArchInfoVersion) return Status::IncompatibleStructVersion;
    if (!valid_handle(handle, index)) return Status::InvalidHandle;
    const auto& gpu = gpu_at(index);
    info->architecture = gpu.architecture;
    info->implementation = gpu.implementation;
    info->revision = 0xA1;
    return Status::Ok;
}
Status fake_sensors(NvPhysicalGpuHandle handle, NvThermalSensors* sensors) {
    ++state.sensor_calls;
    if (!sensors) return Status::InvalidArgument;
    if (sensors->version != kThermalSensorsVersion) return Status::IncompatibleStructVersion;
    unsigned index = 0;
    if (!valid_handle(handle, index)) return Status::InvalidHandle;
    if (state.invalidate_pending) {
        state.invalidate_pending = false;
        ++state.generation;
        return Status::HandleInvalidated;
    }
    const NvU32 requested = sensors->mask;
    const bool single_bit = requested != 0 && (requested & (requested - 1)) == 0;
    const unsigned allowed = state.sensor_bit_limit >= 32
        ? 0xFFFFFFFFu : ((1u << std::max(0, state.sensor_bit_limit)) - 1u);
    if (single_bit) {
        int bit = 0;
        while (((1u << bit) & requested) == 0) ++bit;
        if (bit >= state.sensor_bit_limit) {
            return static_cast<Status>(state.mask_probe_fail_status);
        }
        sensors->mask = requested;
        return Status::Ok;
    }
    const auto configured = static_cast<Status>(state.sensors_status);
    if (configured != Status::Ok) return configured;
    if (state.sensors_fail_remaining > 0) {
        --state.sensors_fail_remaining;
        return static_cast<Status>(state.sensors_fail_status);
    }
    if (requested == 0 || (requested & ~allowed) != 0) return Status::InvalidArgument;
    for (std::size_t i = 0; i < state.raw.size(); ++i)
        sensors->temperatures[i] = state.raw[i];
    sensors->mask = state.returned_mask_override ? state.returned_mask : requested;
    return Status::Ok;
}

template <class Fn>
void* addr(Fn fn) {
    void* pointer = nullptr;
    static_assert(sizeof(Fn) == sizeof(pointer));
    std::memcpy(&pointer, &fn, sizeof(pointer));
    return pointer;
}
}

#ifndef TST_FAKE_NVAPI_NO_QUERY
extern "C" void* nvapi_QueryInterface(unsigned int id) {
    if (state.missing_interface != 0 && id == state.missing_interface) return nullptr;
    switch (id) {
    case kInterfaceInitialize: return addr(&fake_initialize);
    case kInterfaceUnload: return addr(&fake_unload);
    case kInterfaceEnumPhysicalGpus: return addr(&fake_enum);
    case kInterfaceGpuGetFullName: return addr(&fake_name);
    case kInterfaceGpuGetBusId: return addr(&fake_bus);
    case kInterfaceGpuGetBusSlotId: return addr(&fake_slot);
    case kInterfaceGpuGetPciIdentifiers: return addr(&fake_pci);
    case kInterfaceGpuGetArchInfo: return addr(&fake_arch);
    case kInterfaceGpuGetThermalSensors: return addr(&fake_sensors);
    default: return nullptr;
    }
}
#endif

extern "C" {
void tst_fake_nvapi_reset() { reset_state(); }
void tst_fake_nvapi_set_gpu_count(int count) {
    state.gpu_count = std::max(0, std::min(count, static_cast<int>(kMaxFakeGpus)));
}
void tst_fake_nvapi_set_gpu_bus(int index, unsigned bus) {
    if (index >= 0 && index < static_cast<int>(kMaxFakeGpus)) gpu_at(index).bus = bus;
}
void tst_fake_nvapi_set_gpu_slot(int index, unsigned slot) {
    if (index >= 0 && index < static_cast<int>(kMaxFakeGpus)) gpu_at(index).slot = slot;
}
void tst_fake_nvapi_set_gpu_pci(int index, unsigned raw_device, unsigned subsystem,
                                unsigned revision, unsigned extended) {
    if (index < 0 || index >= static_cast<int>(kMaxFakeGpus)) return;
    auto& gpu = gpu_at(index);
    gpu.raw_device = raw_device;
    gpu.subsystem = subsystem;
    gpu.revision = revision;
    gpu.extended = extended;
}
void tst_fake_nvapi_set_gpu_arch(int index, unsigned architecture, unsigned implementation) {
    if (index < 0 || index >= static_cast<int>(kMaxFakeGpus)) return;
    gpu_at(index).architecture = architecture;
    gpu_at(index).implementation = implementation;
}
void tst_fake_nvapi_set_initialize_status(int status) { state.initialize_status = status; }
void tst_fake_nvapi_set_enumeration_status(int status) { state.enumeration_status = status; }
void tst_fake_nvapi_set_thermal_sensors_status(int status) { state.sensors_status = status; }
void tst_fake_nvapi_set_sensor_bit_limit(int bit_limit) {
    state.sensor_bit_limit = std::max(0, std::min(bit_limit, 32));
}
void tst_fake_nvapi_set_mask_probe_fail_status(int status) {
    state.mask_probe_fail_status = status;
}
void tst_fake_nvapi_set_raw(int channel, int raw) {
    if (channel >= 0 && channel < static_cast<int>(kThermalSensorTemperatureCount))
        state.raw[static_cast<std::size_t>(channel)] = raw;
}
void tst_fake_nvapi_set_returned_mask_override(int enabled, unsigned mask) {
    state.returned_mask_override = enabled != 0;
    state.returned_mask = mask;
}
void tst_fake_nvapi_set_sensors_fail_count(int count, int status) {
    state.sensors_fail_remaining = std::max(0, count);
    state.sensors_fail_status = status;
}
void tst_fake_nvapi_invalidate_next_sensor_call() { state.invalidate_pending = true; }
void tst_fake_nvapi_set_reorder(int enabled) { state.reorder = enabled != 0; }
void tst_fake_nvapi_set_missing_interface(unsigned id) { state.missing_interface = id; }
unsigned tst_fake_nvapi_init_calls() { return state.init_calls; }
unsigned tst_fake_nvapi_unload_calls() { return state.unload_calls; }
unsigned tst_fake_nvapi_enum_calls() { return state.enum_calls; }
unsigned tst_fake_nvapi_sensor_calls() { return state.sensor_calls; }
}
