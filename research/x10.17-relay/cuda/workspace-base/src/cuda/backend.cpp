// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
#include "tst/cuda.hpp"
#include <limits>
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
