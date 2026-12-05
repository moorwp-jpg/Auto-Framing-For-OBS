#include "thread_qos.hpp"

#include <atomic>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <memory>
#include <new>
#endif

namespace autoframing {

bool request_high_thread_qos() noexcept {
#ifdef _WIN32
    THREAD_POWER_THROTTLING_STATE state{
        THREAD_POWER_THROTTLING_CURRENT_VERSION,
        THREAD_POWER_THROTTLING_EXECUTION_SPEED,
        0,
    };
    return SetThreadInformation(GetCurrentThread(), ThreadPowerThrottling, &state, sizeof(state)) != FALSE;
#else
    return false;
#endif
}

bool ensure_high_thread_qos_for_current_thread() noexcept {
    thread_local const bool requested = request_high_thread_qos();
    return requested;
}

bool claim_thread_qos_failure_report() noexcept {
    static std::atomic_flag reported = ATOMIC_FLAG_INIT;
    return !reported.test_and_set(std::memory_order_relaxed);
}

#ifdef _WIN32
namespace {

struct ThreadStart {
    void (*worker)(void*);
    void* parameter;
};

DWORD WINAPI run_high_qos_thread(void* context) {
    std::unique_ptr<ThreadStart> start(static_cast<ThreadStart*>(context));
    const auto [worker, parameter] = *start;
    start.reset();

    request_high_thread_qos();
    worker(parameter);
    return 0;
}

} // namespace

void* start_high_qos_thread(void (*worker)(void*), void* parameter) noexcept {
    auto* start = new (std::nothrow) ThreadStart{worker, parameter};
    if (start == nullptr)
        return nullptr;

    HANDLE handle = CreateThread(nullptr, 0, run_high_qos_thread, start, 0, nullptr);
    if (handle == nullptr)
        delete start;
    return handle;
}

void join_high_qos_thread(void* handle) noexcept {
    WaitForSingleObject(handle, INFINITE);
    CloseHandle(handle);
}
#endif

} // namespace autoframing
