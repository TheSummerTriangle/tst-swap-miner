// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
#include "tst/cuda.hpp"
#include <limits>
#include <optional>
#include <utility>

namespace tst::cuda {
Error::Error(ErrorCode code, std::string message, int native_code)
    : std::runtime_error(std::move(message)), code_(code), native_code_(native_code) {}
std::string_view describe(ErrorCode code) noexcept {
    switch (code) {
    case ErrorCode::not_built: return "not-built";
    case ErrorCode::no_device: return "no-device";
    case ErrorCode::invalid_device: return "invalid-device";
    case ErrorCode::driver: return "driver-error";
    case ErrorCode::invalid_request: return "invalid-request";
    case ErrorCode::memory_limit: return "memory-limit";
    case ErrorCode::cancelled: return "cancelled";
    case ErrorCode::kernels_unavailable: return "kernels-unavailable";
    }
    return "unknown";
}
ErrorCode classify_cuda_status(int native_code) noexcept {
    switch (native_code) {
    case 2:   // CUDA_ERROR_OUT_OF_MEMORY / cudaErrorMemoryAllocation
        return ErrorCode::memory_limit;
    case 100: // CUDA_ERROR_NO_DEVICE / cudaErrorNoDevice
        return ErrorCode::no_device;
    case 101: // CUDA_ERROR_INVALID_DEVICE / cudaErrorInvalidDevice
        return ErrorCode::invalid_device;
    case 35:  // cudaErrorInsufficientDriver
    case 209: // cudaErrorNoKernelImageForDevice
    case 218: // CUDA_ERROR_INVALID_PTX / cudaErrorInvalidPtx
    case 222: // CUDA_ERROR_UNSUPPORTED_PTX_VERSION / cudaErrorUnsupportedPtxVersion
    case 223: // CUDA_ERROR_JIT_COMPILATION_DISABLED / cudaErrorJitCompilationDisabled
        return ErrorCode::kernels_unavailable;
    default:
        return ErrorCode::driver;
    }
}
std::string_view cuda_status_guidance(int native_code) noexcept {
    switch (native_code) {
    case 2:
        return "GPU memory allocation failed; free VRAM or reduce concurrent GPU usage";
    case 35:
        return "installed NVIDIA driver is older than the CUDA runtime requires; install an official NVIDIA R580+ driver with CUDA 13.x support";
    case 36: // cudaErrorCallRequiresNewerDriver
        return "CUDA runtime feature requires a newer NVIDIA driver; update the official NVIDIA R580+ driver (CUDA 13.x minor-version compatibility limits apply)";
    case 46: // CUDA_ERROR_DEVICE_UNAVAILABLE / cudaErrorDevicesUnavailable
        return "CUDA device is unavailable or busy; close exclusive GPU consumers and retry";
    case 100:
        return "no CUDA device detected; connect an NVIDIA GPU and verify driver visibility";
    case 101:
        return "GPU ordinal is not available; verify GPU 0 is visible to the driver";
    case 201: // CUDA_ERROR_INVALID_CONTEXT / cudaErrorDeviceUninitialized
        return "CUDA context is not initialized; restart the session";
    case 209:
        return "no compatible native cubin image is available for this GPU and no usable PTX fallback was loaded; use a package with a matching native image or install a driver supporting PTX JIT (API 13050+)";
    case 218:
        return "PTX JIT compilation failed; use a native compiled package or update the official NVIDIA driver";
    case 222:
        return "PTX JIT is unsupported by the installed driver; use a native cubin package or install/update the official NVIDIA driver";
    case 223:
        return "PTX JIT compilation is disabled; enable JIT or use a native cubin package";
    case 700: // cudaErrorIllegalAddress
        return "CUDA kernel accessed invalid memory; session is invalidated and requires restart";
    case 709: // CUDA_ERROR_CONTEXT_IS_DESTROYED / cudaErrorContextIsDestroyed
        return "CUDA context was lost or destroyed; restart the session";
    case 719: // CUDA_ERROR_LAUNCH_FAILED / cudaErrorLaunchFailure
        return "CUDA kernel launch failed with a device exception; restart the session and verify solver state";
    default:
        return {};
    }
}
namespace {
void cancelled(std::stop_token stop) {
    if (stop.stop_requested()) throw Error(ErrorCode::cancelled, "CUDA operation cancelled");
}
void record(const std::shared_ptr<CleanupStatus>& status, int code) noexcept {
    if (code != 0) {
        status->last_native_error.store(code);
        status->failures.fetch_add(1);
    }
}
}
std::vector<DeviceInfo> detect(Driver& driver, std::stop_token stop) {
    cancelled(stop);
    driver.initialize();
    cancelled(stop);
    const int count = driver.device_count();
    if (count < 0) throw Error(ErrorCode::driver, "Driver returned a negative device count");
    std::vector<DeviceInfo> result;
    for (int i = 0; i < count; ++i) {
        cancelled(stop);
        result.push_back(driver.device_info(i));
    }
    cancelled(stop);
    return result;
}
DeviceInfo select_by_uuid(Driver& driver, std::string_view uuid, std::stop_token stop) {
    if (uuid.empty())
        throw Error(ErrorCode::invalid_request, "Device UUID must not be empty");
    const auto devices = detect(driver, stop);
    std::optional<DeviceInfo> matched;
    for (const auto& dev : devices) {
        if (dev.uuid == uuid) {
            if (matched)
                throw Error(ErrorCode::invalid_device, "Ambiguous duplicate device UUID: " + std::string(uuid));
            matched = dev;
        }
    }
    if (!matched)
        throw Error(ErrorCode::invalid_device, "No CUDA device matches UUID: " + std::string(uuid));
    return *matched;
}
namespace detail {
struct State {
    std::shared_ptr<Driver> driver;
    std::shared_ptr<CleanupStatus> cleanup;
    DeviceInfo device;
    AllocationPolicy policy;
    Context context = 0;
    std::uint64_t live_bytes = 0;
    ~State() {
        if (context) record(cleanup, driver->release_primary(device.ordinal));
    }
};
}
namespace {
class Binding {
public:
    explicit Binding(detail::State& state) : state_(state) { state_.driver->push_context(state_.context); }
    ~Binding() { record(state_.cleanup, state_.driver->pop_context()); }
    Binding(const Binding&) = delete;
    Binding& operator=(const Binding&) = delete;
private:
    detail::State& state_;
};
void healthy(const detail::State& state) {
    if (state.cleanup->failures.load() != 0)
        throw Error(ErrorCode::driver, "CUDA session disabled after a cleanup failure",
                    state.cleanup->last_native_error.load());
}
MemoryInfo checked_memory(detail::State& state) {
    auto info = state.driver->memory_info();
    if (info.free_bytes > info.total_bytes)
        throw Error(ErrorCode::driver, "Driver returned inconsistent VRAM accounting");
    return info;
}
}
Session::Session(std::shared_ptr<Driver> driver, int ordinal, AllocationPolicy policy,
                 std::stop_token stop, std::shared_ptr<CleanupStatus> cleanup) {
    cancelled(stop);
    if (!driver || !cleanup || policy.budget_bytes == 0)
        throw Error(ErrorCode::invalid_request, "Driver, cleanup status and nonzero allocation budget required");
    if (ordinal < 0) throw Error(ErrorCode::invalid_device, "Negative device ordinal");
    auto state = std::make_shared<detail::State>();
    state->driver = std::move(driver);
    state->cleanup = std::move(cleanup);
    state->policy = policy;
    state->driver->initialize();
    cancelled(stop);
    if (ordinal >= state->driver->device_count())
        throw Error(ErrorCode::invalid_device, "Device ordinal is not available");
    state->device = state->driver->device_info(ordinal);
    // Use the requested ordinal for balanced retain/release, never a provider's label.
    state->device.ordinal = ordinal;
    cancelled(stop);
    state->context = state->driver->retain_primary(ordinal);
    if (!state->context) throw Error(ErrorCode::driver, "Driver returned a null context");
    cancelled(stop); // state unwinds and releases even if cancelled during retain
    state_ = std::move(state);
}
const DeviceInfo& Session::device() const noexcept { return state_->device; }
std::shared_ptr<CleanupStatus> Session::cleanup_status() const noexcept { return state_->cleanup; }
MemoryInfo Session::memory(std::stop_token stop) const {
    cancelled(stop);
    healthy(*state_);
    Binding binding(*state_);
    auto info = checked_memory(*state_);
    cancelled(stop);
    return info;
}
Buffer Session::allocate(std::uint64_t bytes, std::stop_token stop) const {
    cancelled(stop);
    healthy(*state_);
    if (!bytes || bytes > std::numeric_limits<std::size_t>::max())
        throw Error(ErrorCode::invalid_request, "Allocation must fit nonzero host size_t");
    if (bytes > state_->policy.budget_bytes - state_->live_bytes)
        throw Error(ErrorCode::memory_limit, "Session allocation budget exceeded");
    Binding binding(*state_);
    const auto info = checked_memory(*state_);
    cancelled(stop);
    if (info.free_bytes < state_->policy.reserve_bytes || bytes > info.free_bytes - state_->policy.reserve_bytes)
        throw Error(ErrorCode::memory_limit, "Insufficient free VRAM after reserve");
    const Address address = state_->driver->allocate(bytes); // may still fail: snapshot is not a guarantee
    if (!address) throw Error(ErrorCode::driver, "Driver returned a null allocation");
    state_->live_bytes += bytes;
    Buffer buffer(state_, address, bytes);
    cancelled(stop); // rollback via Buffer, including cancellation during allocation
    return buffer;
}
Buffer::Buffer(std::shared_ptr<detail::State> state, Address address, std::uint64_t bytes)
    : state_(std::move(state)), address_(address), bytes_(bytes) {}
Buffer::~Buffer() { reset(); }
Buffer::Buffer(Buffer&& other) noexcept
    : state_(std::move(other.state_)), address_(std::exchange(other.address_, 0)), bytes_(std::exchange(other.bytes_, 0)) {}
Buffer& Buffer::operator=(Buffer&& other) noexcept {
    if (this != &other) {
        reset(); state_ = std::move(other.state_);
        address_ = std::exchange(other.address_, 0); bytes_ = std::exchange(other.bytes_, 0);
    }
    return *this;
}
void Buffer::reset() noexcept {
    if (address_) {
        try {
            Binding binding(*state_);
            const int code = state_->driver->free(address_);
            record(state_->cleanup, code);
            // Failed frees keep their budget charged for the lifetime of this context.
            if (code == 0) state_->live_bytes -= bytes_;
        } catch (const Error& error) {
            record(state_->cleanup, error.native_code() ? error.native_code() : -1);
        } catch (...) { record(state_->cleanup, -1); }
    }
    address_ = 0; bytes_ = 0; state_.reset();
}
void Session::with_context(const std::function<void()>& operation, std::stop_token stop) const {
    cancelled(stop);
    healthy(*state_);
    Binding binding(*state_);
    operation();
}
} // namespace tst::cuda
