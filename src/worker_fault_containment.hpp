#pragma once

#include <atomic>
#include <cstdint>
#include <exception>
#include <utility>

namespace autoframing {

enum class WorkerFault : uint8_t {
    None,
    StandardException,
    UnknownException,
    ThreadStartFailure,
};

inline bool worker_faulted(WorkerFault fault) noexcept { return fault != WorkerFault::None; }

template <typename Operation> WorkerFault contain_worker_operation(Operation&& operation) noexcept {
    try {
        std::forward<Operation>(operation)();
        return WorkerFault::None;
    } catch (const std::exception&) {
        return WorkerFault::StandardException;
    } catch (...) {
        return WorkerFault::UnknownException;
    }
}

inline WorkerFault thread_start_fault(WorkerFault fault) noexcept {
    return worker_faulted(fault) ? WorkerFault::ThreadStartFailure : WorkerFault::None;
}

inline bool worker_fault_is_reportable(WorkerFault fault, bool stopping) noexcept {
    return worker_faulted(fault) && !stopping;
}

inline bool latch_first_worker_fault(std::atomic<WorkerFault>& latch, WorkerFault fault) noexcept {
    if (!worker_faulted(fault)) {
        return false;
    }

    WorkerFault expected = WorkerFault::None;
    return latch.compare_exchange_strong(expected, fault, std::memory_order_acq_rel, std::memory_order_acquire);
}

inline bool worker_result_is_accepted(WorkerFault fault, uint64_t result_generation,
                                      uint64_t current_generation) noexcept {
    return !worker_faulted(fault) && result_generation == current_generation;
}

inline bool worker_accepts_submission(WorkerFault fault, bool stop_worker, bool pending_frame_available) noexcept {
    return !worker_faulted(fault) && !stop_worker && !pending_frame_available;
}

inline bool worker_fault_requires_passthrough(WorkerFault fault) noexcept { return worker_faulted(fault); }

inline bool worker_fault_allows_update(WorkerFault fault) noexcept { return !worker_faulted(fault); }

inline bool worker_fault_status_is_authoritative(WorkerFault fault) noexcept { return worker_faulted(fault); }

} // namespace autoframing
