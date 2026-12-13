#pragma once

#include "worker_fault_containment.hpp"

#include <atomic>
#include <cstdint>
#include <exception>
#include <mutex>
#include <new>
#include <utility>

namespace autoframing {

enum class CallbackExceptionClass : uint8_t {
    None,
    BadAllocation,
    StandardException,
    UnknownException,
};

enum class CallbackBoundary : uint8_t {
    None,
    Update,
    VideoTick,
    FilterVideo,
    VideoRender,
    LockCurrentSubject,
    UnlockSubject,
};

using CallbackFaultCode = uint16_t;
inline constexpr CallbackFaultCode no_callback_fault = 0;

constexpr CallbackFaultCode make_callback_fault(CallbackBoundary boundary, CallbackExceptionClass exception) noexcept {
    return exception == CallbackExceptionClass::None || boundary == CallbackBoundary::None
               ? no_callback_fault
               : static_cast<CallbackFaultCode>((static_cast<CallbackFaultCode>(boundary) << 8U) |
                                                static_cast<CallbackFaultCode>(exception));
}

constexpr bool callback_faulted(CallbackFaultCode fault) noexcept { return fault != no_callback_fault; }

constexpr CallbackBoundary callback_fault_boundary(CallbackFaultCode fault) noexcept {
    return static_cast<CallbackBoundary>((fault >> 8U) & 0xffU);
}

constexpr CallbackExceptionClass callback_fault_exception(CallbackFaultCode fault) noexcept {
    return static_cast<CallbackExceptionClass>(fault & 0xffU);
}

inline bool latch_first_callback_fault(std::atomic<CallbackFaultCode>& latch, CallbackBoundary boundary,
                                       CallbackExceptionClass exception) noexcept {
    const CallbackFaultCode fault = make_callback_fault(boundary, exception);
    if (!callback_faulted(fault)) {
        return false;
    }

    CallbackFaultCode expected = no_callback_fault;
    return latch.compare_exchange_strong(expected, fault, std::memory_order_acq_rel, std::memory_order_acquire);
}

enum class FilterFaultAuthority : uint8_t {
    None,
    Worker,
    Callback,
};

inline bool latch_first_filter_fault(std::atomic<FilterFaultAuthority>& latch,
                                     FilterFaultAuthority authority) noexcept {
    if (authority == FilterFaultAuthority::None) {
        return false;
    }

    FilterFaultAuthority expected = FilterFaultAuthority::None;
    return latch.compare_exchange_strong(expected, authority, std::memory_order_acq_rel, std::memory_order_acquire);
}

inline bool filter_faulted(WorkerFault worker_fault, CallbackFaultCode callback_fault) noexcept {
    return worker_faulted(worker_fault) || callback_faulted(callback_fault);
}

inline bool filter_fault_requires_passthrough(WorkerFault worker_fault, CallbackFaultCode callback_fault) noexcept {
    return filter_faulted(worker_fault, callback_fault);
}

inline bool filter_fault_allows_update(WorkerFault worker_fault, CallbackFaultCode callback_fault) noexcept {
    return !filter_faulted(worker_fault, callback_fault);
}

inline bool filter_result_is_accepted(WorkerFault worker_fault, CallbackFaultCode callback_fault,
                                      uint64_t result_generation, uint64_t current_generation) noexcept {
    return !filter_faulted(worker_fault, callback_fault) && result_generation == current_generation;
}

inline bool filter_accepts_submission(WorkerFault worker_fault, CallbackFaultCode callback_fault, bool stop_worker,
                                      bool pending_frame_available) noexcept {
    return !filter_faulted(worker_fault, callback_fault) && !stop_worker && !pending_frame_available;
}

inline void request_fault_status_publication(std::atomic<bool>& pending) noexcept {
    pending.store(true, std::memory_order_release);
}

inline bool fault_status_publication_requested(const std::atomic<bool>& pending, bool fault_active) noexcept {
    return fault_active && pending.load(std::memory_order_acquire);
}

template <typename FaultActive, typename Publisher>
void publish_ordinary_status(std::mutex& status_mutex, std::atomic<bool>& fault_status_pending,
                             FaultActive&& fault_active, Publisher&& publisher) {
    std::lock_guard<std::mutex> lock(status_mutex);
    publisher();
    if (fault_active()) {
        request_fault_status_publication(fault_status_pending);
    }
}

template <typename FaultActive, typename Publisher>
bool publish_fault_status_if_requested(std::mutex& status_mutex, std::atomic<bool>& fault_status_pending,
                                       FaultActive&& fault_active, Publisher&& publisher) {
    if (!fault_status_publication_requested(fault_status_pending, fault_active())) {
        return false;
    }

    std::lock_guard<std::mutex> lock(status_mutex);
    if (!fault_status_publication_requested(fault_status_pending, fault_active())) {
        return false;
    }

    publisher();
    fault_status_pending.store(false, std::memory_order_release);
    return true;
}

template <typename Reporter>
void report_callback_exception(Reporter&& reporter, CallbackExceptionClass exception) noexcept {
    try {
        std::forward<Reporter>(reporter)(exception);
    } catch (...) {
        // Reporting is optional; containment and the callback fallback remain authoritative.
    }
}

template <typename Operation, typename Reporter>
CallbackExceptionClass contain_callback_void(Operation&& operation, Reporter&& reporter) noexcept {
    try {
        std::forward<Operation>(operation)();
        return CallbackExceptionClass::None;
    } catch (const std::bad_alloc&) {
        report_callback_exception(std::forward<Reporter>(reporter), CallbackExceptionClass::BadAllocation);
        return CallbackExceptionClass::BadAllocation;
    } catch (const std::exception&) {
        report_callback_exception(std::forward<Reporter>(reporter), CallbackExceptionClass::StandardException);
        return CallbackExceptionClass::StandardException;
    } catch (...) {
        report_callback_exception(std::forward<Reporter>(reporter), CallbackExceptionClass::UnknownException);
        return CallbackExceptionClass::UnknownException;
    }
}

template <typename Result, typename Operation, typename Reporter>
Result contain_callback_value(Operation&& operation, Result fallback, Reporter&& reporter) noexcept {
    try {
        return std::forward<Operation>(operation)();
    } catch (const std::bad_alloc&) {
        report_callback_exception(std::forward<Reporter>(reporter), CallbackExceptionClass::BadAllocation);
    } catch (const std::exception&) {
        report_callback_exception(std::forward<Reporter>(reporter), CallbackExceptionClass::StandardException);
    } catch (...) {
        report_callback_exception(std::forward<Reporter>(reporter), CallbackExceptionClass::UnknownException);
    }
    return fallback;
}

template <typename Resource, typename Cleanup> class CallbackResourceGuard {
  public:
    CallbackResourceGuard(Resource* resource, Cleanup cleanup) : resource_(resource), cleanup_(std::move(cleanup)) {}
    ~CallbackResourceGuard() noexcept { reset(); }

    CallbackResourceGuard(const CallbackResourceGuard&) = delete;
    CallbackResourceGuard& operator=(const CallbackResourceGuard&) = delete;

    Resource* get() const noexcept { return resource_; }

    Resource* release() noexcept {
        Resource* released = resource_;
        resource_ = nullptr;
        return released;
    }

    void reset(Resource* replacement = nullptr) noexcept {
        Resource* previous = resource_;
        resource_ = replacement;
        if (previous == nullptr) {
            return;
        }
        try {
            cleanup_(previous);
        } catch (...) {
            // Cleanup failures cannot escape an OBS callback boundary.
        }
    }

  private:
    Resource* resource_ = nullptr;
    Cleanup cleanup_;
};

template <typename Resource, typename Cleanup>
CallbackResourceGuard<Resource, Cleanup> make_callback_resource_guard(Resource* resource, Cleanup cleanup) {
    return CallbackResourceGuard<Resource, Cleanup>(resource, std::move(cleanup));
}

} // namespace autoframing
