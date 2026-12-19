// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
#include "tst/cuda.hpp"
#ifdef TST_HAS_CUDA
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
    ErrorCode code = ErrorCode::driver;
    if (result == CUDA_ERROR_NO_DEVICE) code = ErrorCode::no_device;
    if (result == CUDA_ERROR_INVALID_DEVICE) code = ErrorCode::invalid_device;
    if (result == CUDA_ERROR_OUT_OF_MEMORY) code = ErrorCode::memory_limit;
    throw Error(code, std::string(operation) + ": " + (name ? name : "CUDA error") +
                " (" + (description ? description : "no description") + ")", static_cast<int>(result));
}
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
        checked(cuDeviceGetName(name, sizeof(name), dev), "cuDeviceGetName");
        checked(cuDeviceGetPCIBusId(pci, sizeof(pci), dev), "cuDeviceGetPCIBusId");
        std::size_t total = 0;
        checked(cuDeviceTotalMem(&total, dev), "cuDeviceTotalMem");
        DeviceInfo info;
        info.ordinal = ordinal; info.name = name; info.pci_bus_id = pci;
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
