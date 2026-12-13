#include "callback_exception_containment.hpp"

#include <atomic>
#include <condition_variable>
#include <iostream>
#include <mutex>
#include <new>
#include <stdexcept>
#include <string>
#include <thread>

using namespace autoframing;

namespace {

void require(bool condition, const std::string& message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void no_throw_operation() noexcept {}
void no_throw_reporter(CallbackExceptionClass) noexcept {}
int normal_value_operation() noexcept { return 7; }

void void_and_value_operations_preserve_normal_results() {
    static_assert(noexcept(contain_callback_void(&no_throw_operation, &no_throw_reporter)),
                  "void callback containment remains noexcept");
    static_assert(noexcept(contain_callback_value<int>(&normal_value_operation, -1, &no_throw_reporter)),
                  "value callback containment remains noexcept");

    int calls = 0;
    const CallbackExceptionClass result =
        contain_callback_void([&calls] { ++calls; }, [](CallbackExceptionClass) noexcept {});
    require(result == CallbackExceptionClass::None, "normal void operation reports no exception");
    require(calls == 1, "normal void operation executes exactly once");
    require(contain_callback_value<int>([] { return 42; }, -1, [](CallbackExceptionClass) noexcept {}) == 42,
            "normal value callback preserves its result");
}

void every_exception_class_is_contained() {
    CallbackExceptionClass reported = CallbackExceptionClass::None;
    auto reporter = [&reported](CallbackExceptionClass exception) { reported = exception; };

    require(contain_callback_void([] { throw std::bad_alloc(); }, reporter) == CallbackExceptionClass::BadAllocation,
            "bad_alloc is classified separately");
    require(reported == CallbackExceptionClass::BadAllocation, "bad_alloc is reported");
    reported = CallbackExceptionClass::None;
    require(contain_callback_void([] { throw std::runtime_error("private detail"); }, reporter) ==
                CallbackExceptionClass::StandardException,
            "other standard exceptions are contained");
    require(reported == CallbackExceptionClass::StandardException, "standard exception is reported");
    reported = CallbackExceptionClass::None;
    require(contain_callback_void([] { throw 7; }, reporter) == CallbackExceptionClass::UnknownException,
            "unknown exceptions are contained");
    require(reported == CallbackExceptionClass::UnknownException, "unknown exception is reported");

    require(contain_callback_value<int>([]() -> int { throw std::bad_alloc(); }, 11, reporter) == 11,
            "bad_alloc uses the exact value fallback");
    require(contain_callback_value<int>([]() -> int { throw std::logic_error("private detail"); }, 12, reporter) == 12,
            "standard exception uses the exact value fallback");
    require(contain_callback_value<int>([]() -> int { throw 1; }, 13, reporter) == 13,
            "unknown exception uses the exact value fallback");
}

void throwing_reporter_cannot_escape() {
    require(contain_callback_void([] { throw std::bad_alloc(); },
                                  [](CallbackExceptionClass) { throw std::runtime_error("reporter"); }) ==
                CallbackExceptionClass::BadAllocation,
            "throwing reporter does not escape void containment");
    require(contain_callback_value<int>([]() -> int { throw 9; }, 17,
                                        [](CallbackExceptionClass) { throw std::bad_alloc(); }) == 17,
            "throwing reporter does not replace the configured value fallback");
}

void first_operational_fault_wins_and_forces_fail_stop() {
    std::atomic<CallbackFaultCode> callback_fault{no_callback_fault};
    require(
        latch_first_callback_fault(callback_fault, CallbackBoundary::VideoTick, CallbackExceptionClass::BadAllocation),
        "first callback fault latches");
    require(!latch_first_callback_fault(callback_fault, CallbackBoundary::VideoRender,
                                        CallbackExceptionClass::UnknownException),
            "later callback fault cannot replace the first");
    const CallbackFaultCode fault = callback_fault.load();
    require(callback_fault_boundary(fault) == CallbackBoundary::VideoTick,
            "first callback boundary remains authoritative");
    require(callback_fault_exception(fault) == CallbackExceptionClass::BadAllocation,
            "first exception classification remains authoritative");
    require(filter_fault_requires_passthrough(WorkerFault::None, fault), "callback fault forces pass-through");
    require(!filter_fault_allows_update(WorkerFault::None, fault), "callback fault rejects later updates");
    require(!filter_accepts_submission(WorkerFault::None, fault, false, false),
            "callback fault rejects worker submission");
    require(!filter_result_is_accepted(WorkerFault::None, fault, 3, 3),
            "callback fault rejects an otherwise current result");
    require(!filter_result_is_accepted(WorkerFault::None, no_callback_fault, 2, 3),
            "generation invalidation rejects stale results");
}

void healthy_and_non_operational_results_remain_truthful() {
    require(!filter_fault_requires_passthrough(WorkerFault::None, no_callback_fault),
            "healthy callbacks do not force pass-through");
    require(filter_fault_allows_update(WorkerFault::None, no_callback_fault), "healthy callbacks allow updates");
    require(filter_accepts_submission(WorkerFault::None, no_callback_fault, false, false),
            "healthy callbacks allow bounded submission");
    require(filter_result_is_accepted(WorkerFault::None, no_callback_fault, 4, 4),
            "healthy current results are accepted");
    require(!contain_callback_value<bool>([]() -> bool { throw std::runtime_error("ui"); }, false,
                                          [](CallbackExceptionClass) noexcept {}),
            "non-operational UI failure cannot report success");
}

struct StatusPublicationHarness {
    std::mutex status_mutex;
    std::atomic<bool> fault_status_pending{false};
    std::atomic<WorkerFault> worker_fault{WorkerFault::None};
    std::atomic<CallbackFaultCode> callback_fault{no_callback_fault};
    std::atomic<FilterFaultAuthority> authority{FilterFaultAuthority::None};
    std::string status = "initial";
    int fault_publication_count = 0;

    bool fault_active() const noexcept {
        return filter_faulted(worker_fault.load(std::memory_order_acquire),
                              callback_fault.load(std::memory_order_acquire));
    }

    void latch_callback() noexcept {
        if (latch_first_callback_fault(callback_fault, CallbackBoundary::Update,
                                       CallbackExceptionClass::StandardException)) {
            latch_first_filter_fault(authority, FilterFaultAuthority::Callback);
            request_fault_status_publication(fault_status_pending);
        }
    }

    void latch_worker() noexcept {
        if (latch_first_worker_fault(worker_fault, WorkerFault::StandardException)) {
            latch_first_filter_fault(authority, FilterFaultAuthority::Worker);
            request_fault_status_publication(fault_status_pending);
        }
    }

    void publish_ordinary(std::string value) {
        publish_ordinary_status(
            status_mutex, fault_status_pending, [this]() noexcept { return fault_active(); },
            [&] { status = std::move(value); });
    }

    bool publish_fault(bool fail_allocation = false) {
        return publish_fault_status_if_requested(
            status_mutex, fault_status_pending, [this]() noexcept { return fault_active(); },
            [&] {
                if (fail_allocation) {
                    throw std::bad_alloc();
                }
                status = authority.load(std::memory_order_acquire) == FilterFaultAuthority::Worker
                             ? "authoritative worker fault"
                             : "authoritative callback fault";
                ++fault_publication_count;
            });
    }
};

void delayed_ordinary_publication_rearms_authoritative_fault_status() {
    StatusPublicationHarness harness;
    std::mutex staging_mutex;
    std::condition_variable staging_cv;
    bool ordinary_started = false;
    bool ordinary_may_finish = false;
    bool initial_fault_check = true;

    std::thread ordinary_publisher([&] {
        initial_fault_check = harness.fault_active();
        {
            std::lock_guard<std::mutex> lock(staging_mutex);
            ordinary_started = true;
        }
        staging_cv.notify_one();

        std::unique_lock<std::mutex> lock(staging_mutex);
        staging_cv.wait(lock, [&] { return ordinary_may_finish; });
        lock.unlock();
        harness.publish_ordinary("Running");
    });

    {
        std::unique_lock<std::mutex> lock(staging_mutex);
        staging_cv.wait(lock, [&] { return ordinary_started; });
    }
    const bool ordinary_began_healthy = !initial_fault_check;
    harness.latch_callback();
    const bool initial_fault_published = harness.publish_fault();
    const bool initial_request_consumed = !harness.fault_status_pending.load();
    const bool initial_status_authoritative = harness.status == "authoritative callback fault";

    {
        std::lock_guard<std::mutex> lock(staging_mutex);
        ordinary_may_finish = true;
    }
    staging_cv.notify_one();
    ordinary_publisher.join();

    require(ordinary_began_healthy, "ordinary publisher begins while healthy and passes its initial check");
    require(initial_fault_published, "fault publication consumes the initial pending request");
    require(initial_request_consumed, "successful fault publication clears the pending request");
    require(initial_status_authoritative, "callback fault is initially authoritative");
    require(harness.status == "Running", "delayed ordinary publisher models the reviewed stale overwrite");
    require(harness.fault_status_pending.load(), "ordinary post-publication check rearms fault status");
    require(harness.publish_fault(), "next contained callback reasserts the fault status");
    require(harness.status == "authoritative callback fault", "quiescent final status restores original authority");
    require(harness.fault_publication_count == 2, "only the initial and required reassertion publish fault status");
    require(!harness.publish_fault(), "steady-state callback does not republish without a pending request");
    require(harness.fault_publication_count == 2, "steady-state callback performs no extra status allocation");
}

void status_publication_orders_preserve_fault_authority() {
    StatusPublicationHarness healthy;
    healthy.publish_ordinary("Running");
    require(healthy.status == "Running", "normal status publication remains unchanged without a fault");
    require(!healthy.fault_status_pending.load(), "healthy publication does not arm fault status");
    require(!healthy.publish_fault(), "healthy callback has no fault status to publish");

    StatusPublicationHarness fault_before_write;
    fault_before_write.latch_callback();
    fault_before_write.publish_ordinary("Running");
    require(fault_before_write.fault_status_pending.load(), "fault immediately before ordinary write stays pending");
    require(fault_before_write.publish_fault(), "fault before write is reasserted");
    require(fault_before_write.status == "authoritative callback fault",
            "fault before ordinary write is the quiescent final status");

    StatusPublicationHarness fault_after_write;
    fault_after_write.publish_ordinary("Running");
    fault_after_write.latch_callback();
    require(fault_after_write.fault_status_pending.load(), "fault immediately after ordinary write requests status");
    require(fault_after_write.publish_fault(), "fault after write is published");
    require(fault_after_write.status == "authoritative callback fault",
            "fault after ordinary write is the quiescent final status");
}

void first_fault_authority_and_fail_stop_survive_ordinary_status() {
    StatusPublicationHarness worker_first;
    worker_first.latch_worker();
    worker_first.latch_callback();
    worker_first.publish_ordinary("Running");
    require(worker_first.publish_fault(), "worker-first status is published");
    require(worker_first.status == "authoritative worker fault", "worker fault remains authoritative when it wins");

    StatusPublicationHarness callback_first;
    callback_first.latch_callback();
    callback_first.latch_worker();
    callback_first.publish_ordinary("Running");
    require(callback_first.publish_fault(), "callback-first status is published");
    require(callback_first.status == "authoritative callback fault",
            "callback fault remains authoritative when it wins");
    require(callback_first.authority.load() == FilterFaultAuthority::Callback,
            "later worker fault cannot replace callback authority");
    require(filter_fault_requires_passthrough(callback_first.worker_fault.load(), callback_first.callback_fault.load()),
            "ordinary status cannot clear pass-through fail-stop state");
    require(!filter_accepts_submission(callback_first.worker_fault.load(), callback_first.callback_fault.load(), false,
                                       false),
            "ordinary status cannot restore capture or submission");
}

void failed_fault_status_publication_remains_retryable() {
    StatusPublicationHarness harness;
    harness.latch_callback();
    bool allocation_failed = false;
    try {
        harness.publish_fault(true);
    } catch (const std::bad_alloc&) {
        allocation_failed = true;
    }
    require(allocation_failed, "fault-status allocation failure propagates to outer callback containment");
    require(harness.fault_active(), "failed status allocation leaves atomic fail-stop active");
    require(harness.fault_status_pending.load(), "failed status allocation leaves bounded retry armed");
    require(harness.publish_fault(), "later contained callback retries fault status publication");
    require(harness.status == "authoritative callback fault", "retry restores the authoritative status");
    require(!harness.fault_status_pending.load(), "successful retry consumes the request without recursion");
    require(!harness.publish_fault(), "consumed retry does not remain permanently armed");
}

struct OwnedState {
    int cleanup_count = 0;
};

void resource_cleanup_and_transfer_are_exact() {
    OwnedState failed;
    {
        auto guard = make_callback_resource_guard(&failed, [](OwnedState* state) { ++state->cleanup_count; });
        require(guard.get() == &failed, "guard owns the partial property-style resource");
    }
    require(failed.cleanup_count == 1, "partial property-style resource is released exactly once");

    OwnedState transferred;
    {
        auto guard = make_callback_resource_guard(&transferred, [](OwnedState* state) { ++state->cleanup_count; });
        require(guard.release() == &transferred, "successful ownership transfer returns the resource");
    }
    require(transferred.cleanup_count == 0, "successful ownership transfer does not trigger cleanup");

    OwnedState partial_filter;
    contain_callback_void(
        [&partial_filter] {
            auto guard =
                make_callback_resource_guard(&partial_filter, [](OwnedState* state) { ++state->cleanup_count; });
            throw std::runtime_error("construction");
        },
        [](CallbackExceptionClass) noexcept {});
    require(partial_filter.cleanup_count == 1, "simulated partial filter construction cleans exactly once");
}

void worker_and_callback_faults_share_first_authority_without_recovery() {
    std::atomic<FilterFaultAuthority> authority{FilterFaultAuthority::None};
    require(latch_first_filter_fault(authority, FilterFaultAuthority::Callback),
            "first filter fault claims diagnostic authority");
    require(!latch_first_filter_fault(authority, FilterFaultAuthority::Worker),
            "later worker fault cannot replace callback diagnostic authority");
    require(authority.load() == FilterFaultAuthority::Callback, "first diagnostic authority remains stable");

    const CallbackFaultCode callback_fault =
        make_callback_fault(CallbackBoundary::Update, CallbackExceptionClass::StandardException);
    require(filter_faulted(WorkerFault::UnknownException, callback_fault), "combined faults keep fail-stop active");
    require(filter_faulted(WorkerFault::UnknownException, no_callback_fault),
            "worker fault remains fail-stop without callback fault");
    require(filter_faulted(WorkerFault::None, callback_fault), "callback fault remains fail-stop without worker fault");
}

} // namespace

int main() {
    try {
        void_and_value_operations_preserve_normal_results();
        every_exception_class_is_contained();
        throwing_reporter_cannot_escape();
        first_operational_fault_wins_and_forces_fail_stop();
        healthy_and_non_operational_results_remain_truthful();
        delayed_ordinary_publication_rearms_authoritative_fault_status();
        status_publication_orders_preserve_fault_authority();
        first_fault_authority_and_fail_stop_survive_ordinary_status();
        failed_fault_status_publication_remains_retryable();
        resource_cleanup_and_transfer_are_exact();
        worker_and_callback_faults_share_first_authority_without_recovery();
    } catch (const std::exception& error) {
        std::cerr << "callback_exception_containment_tests failed: " << error.what() << '\n';
        return 1;
    }

    std::cout << "callback_exception_containment_tests passed\n";
    return 0;
}
