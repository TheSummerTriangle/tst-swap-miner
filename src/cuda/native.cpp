// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
#include "tst/cuda.hpp"
#ifdef TST_HAS_CUDA
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#ifndef LOAD_LIBRARY_SEARCH_SYSTEM32
#define LOAD_LIBRARY_SEARCH_SYSTEM32 0x00000800
#endif
#else
#include <dlfcn.h>
#endif
#include <cstdio>
#include <cuda.h>
#include <limits>
#endif

namespace tst::cuda {
#ifdef TST_HAS_CUDA
namespace {
void checked(CUresult result, const char* operation) {
    if (result == CUDA_SUCCESS) return;
    const char* name = nullptr;
    const char* description = nullptr;
    cuGetErrorName(result, &name);
    cuGetErrorString(result, &description);
    const auto native_code = static_cast<int>(result);
    const auto code = classify_cuda_status(native_code);
    std::string detail = std::string(operation) + ": " + (name ? name : "CUDA error") +
                " (" + (description ? description : "no description") + ")";
    if (const auto guidance = cuda_status_guidance(native_code); !guidance.empty()) {
        detail += "; ";
        detail += guidance;
    }
    throw Error(code, std::move(detail), native_code);
}
#ifdef _WIN32
HMODULE optional_driver_handle() {
    static HMODULE handle = [] {
        if (const auto existing = GetModuleHandleW(L"nvcuda.dll")) return existing;
        return LoadLibraryExW(L"nvcuda.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    }();
    return handle;
}
template <class Fn>
Fn optional_driver_symbol(const char* name) {
    const auto handle = optional_driver_handle();
    return handle ? reinterpret_cast<Fn>(GetProcAddress(handle, name)) : nullptr;
}
#else
void* optional_driver_handle() {
    static void* handle = dlopen("libcuda.so.1", RTLD_LAZY | RTLD_LOCAL);
    return handle;
}
template <class Fn>
Fn optional_driver_symbol(const char* name) {
    const auto handle = optional_driver_handle();
    return handle ? reinterpret_cast<Fn>(dlsym(handle, name)) : nullptr;
}
#endif
using DeviceGetPCIBusId = CUresult (CUDAAPI *)(char*, int, CUdevice);
using DeviceGetUuid = CUresult (CUDAAPI *)(CUuuid*, CUdevice);
CUdevice device(int ordinal) {
    CUdevice result{};
    checked(cuDeviceGet(&result, ordinal), "cuDeviceGet");
    return result;
}
int attribute(CUdevice dev, CUdevice_attribute key) {
    int result = 0;
    checked(cuDeviceGetAttribute(&result, key, dev), "cuDeviceGetAttribute");
    return result;
}
class NativeDriver final : public Driver {
public:
    void initialize() override { checked(cuInit(0), "cuInit"); }
    int device_count() override {
        int count = 0; checked(cuDeviceGetCount(&count), "cuDeviceGetCount"); return count;
    }
    DeviceInfo device_info(int ordinal) override {
        const auto dev = device(ordinal);
        char name[256]{}, pci[32]{};
        checked(cuDeviceGetName(name, static_cast<int>(sizeof(name)), dev), "cuDeviceGetName");
        static const auto get_pci = optional_driver_symbol<DeviceGetPCIBusId>("cuDeviceGetPCIBusId");
        static const auto get_uuid = [] {
            if (const auto fn = optional_driver_symbol<DeviceGetUuid>("cuDeviceGetUuid")) return fn;
            return optional_driver_symbol<DeviceGetUuid>("cuDeviceGetUuid_v2");
        }();
        if (get_pci && get_pci(pci, static_cast<int>(sizeof(pci)), dev) == CUDA_SUCCESS)
            pci[sizeof(pci) - 1] = '\0';
        else
            pci[0] = '\0';
        CUuuid raw_uuid{};
        char uuid_buf[48]{};
        if (get_uuid && get_uuid(&raw_uuid, dev) == CUDA_SUCCESS) {
            const auto* b = reinterpret_cast<const unsigned char*>(raw_uuid.bytes);
            std::snprintf(uuid_buf, sizeof(uuid_buf),
                          "GPU-%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
                          b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7],
                          b[8], b[9], b[10], b[11], b[12], b[13], b[14], b[15]);
        }
        std::size_t total = 0;
        checked(cuDeviceTotalMem(&total, dev), "cuDeviceTotalMem");
        DeviceInfo info;
        info.ordinal = ordinal; info.name = name; info.pci_bus_id = pci; info.uuid = uuid_buf;
        info.total_memory_bytes = total;
        info.compute_major = attribute(dev, CU_DEVICE_ATTRIBUTE_COMPUTE_CAPABILITY_MAJOR);
        info.compute_minor = attribute(dev, CU_DEVICE_ATTRIBUTE_COMPUTE_CAPABILITY_MINOR);
        info.multiprocessors = attribute(dev, CU_DEVICE_ATTRIBUTE_MULTIPROCESSOR_COUNT);
        info.warp_size = attribute(dev, CU_DEVICE_ATTRIBUTE_WARP_SIZE);
        info.max_threads_per_block = attribute(dev, CU_DEVICE_ATTRIBUTE_MAX_THREADS_PER_BLOCK);
        return info;
    }
    Context retain_primary(int ordinal) override {
        CUcontext context{};
        checked(cuDevicePrimaryCtxRetain(&context, device(ordinal)), "cuDevicePrimaryCtxRetain");
        return reinterpret_cast<Context>(context);
    }
    int release_primary(int ordinal) noexcept override {
        CUdevice dev{};
        const auto result = cuDeviceGet(&dev, ordinal);
        return static_cast<int>(result == CUDA_SUCCESS ? cuDevicePrimaryCtxRelease(dev) : result);
    }
    void push_context(Context context) override {
        checked(cuCtxPushCurrent(reinterpret_cast<CUcontext>(context)), "cuCtxPushCurrent");
    }
    int pop_context() noexcept override {
        CUcontext context{}; return static_cast<int>(cuCtxPopCurrent(&context));
    }
    MemoryInfo memory_info() override {
        std::size_t free = 0, total = 0;
        checked(cuMemGetInfo(&free, &total), "cuMemGetInfo");
        return {free, total};
    }
    Address allocate(std::uint64_t bytes) override {
        if (!bytes || bytes > std::numeric_limits<std::size_t>::max())
            throw Error(ErrorCode::invalid_request, "CUDA allocation does not fit size_t");
        CUdeviceptr pointer{};
        checked(cuMemAlloc(&pointer, static_cast<std::size_t>(bytes)), "cuMemAlloc");
        return static_cast<Address>(pointer);
    }
    int free(Address address) noexcept override { return static_cast<int>(cuMemFree(static_cast<CUdeviceptr>(address))); }
};
}
bool native_built() noexcept { return true; }
std::shared_ptr<Driver> native_driver() { return std::make_shared<NativeDriver>(); }
#else
bool native_built() noexcept { return false; }
std::shared_ptr<Driver> native_driver() {
    throw Error(ErrorCode::not_built, "CUDA Driver API support was not built; configure TST_ENABLE_CUDA=ON with an existing toolkit");
}
#endif
} // namespace tst::cuda
