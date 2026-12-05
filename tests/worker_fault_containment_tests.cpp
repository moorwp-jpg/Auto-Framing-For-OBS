#include "frame_pipeline.hpp"
#include "worker_fault_containment.hpp"

#include <atomic>
#include <iostream>
#include <new>
#include <stdexcept>
#include <string>

using namespace autoframing;

namespace {

void require(bool condition, const std::string& message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

CaptureSchedulingState due_capture_state() {
    CaptureSchedulingState state;
    state.onnx_backend = true;
    state.worker_enabled = true;
    state.now_ns = 1'200'000'000ULL;
    state.last_submit_ns = 1'000'000'000ULL;
    state.detection_interval_ms = 100;
    return state;
}

void no_throw_operation() noexcept {}

void contained_operations_have_stable_classification() {
    static_assert(noexcept(contain_worker_operation(&no_throw_operation)), "containment boundary remains noexcept");

    bool invoked = false;
    require(contain_worker_operation([&invoked] { invoked = true; }) == WorkerFault::None,
            "normal operation does not report a fault");
    require(invoked, "normal operation is invoked");
    require(contain_worker_operation([] { throw std::runtime_error("test"); }) == WorkerFault::StandardException,
            "runtime_error becomes a standard exception fault");
    require(contain_worker_operation([] { throw std::bad_alloc(); }) == WorkerFault::StandardException,
            "bad_alloc becomes a standard exception fault");
    require(contain_worker_operation([] { throw 7; }) == WorkerFault::UnknownException,
            "non-standard exception becomes an unknown exception fault");
}

void first_fault_wins_permanently() {
    std::atomic<WorkerFault> latch{WorkerFault::None};
    require(latch_first_worker_fault(latch, WorkerFault::StandardException), "first fault latches");
    require(!latch_first_worker_fault(latch, WorkerFault::UnknownException),
            "later fault cannot overwrite first fault");
    require(latch.load() == WorkerFault::StandardException, "latched classification remains the first fault");
}

void worker_fault_remains_authoritative_across_updates() {
    std::atomic<WorkerFault> latch{WorkerFault::None};
    require(worker_fault_allows_update(latch.load()), "healthy worker allows ordinary updates");
    require(!worker_fault_status_is_authoritative(latch.load()), "healthy runtime status is not fault-authoritative");

    require(latch_first_worker_fault(latch, WorkerFault::ThreadStartFailure), "fault latches before reconfiguration");
    require(!worker_fault_allows_update(latch.load()), "faulted worker rejects ordinary updates");
    require(worker_fault_status_is_authoritative(latch.load()), "fault status remains authoritative after update");
    require(!latch_first_worker_fault(latch, WorkerFault::None), "ordinary update cannot clear the fault latch");
    require(latch.load() == WorkerFault::ThreadStartFailure, "attempted reconfiguration preserves the first fault");
    require(worker_fault_requires_passthrough(latch.load()), "attempted reconfiguration retains pass-through");
}

void faulted_pipeline_rejects_capture_results_and_rendering() {
    CaptureSchedulingState healthy = due_capture_state();
    require(should_capture_detection_frame(healthy), "healthy due worker capture behavior is unchanged");

    CaptureSchedulingState faulted = healthy;
    faulted.worker_faulted = true;
    require(!should_capture_detection_frame(faulted), "faulted worker rejects capture scheduling");
    require(worker_accepts_submission(WorkerFault::None, false, false), "healthy worker accepts one submission");
    require(!worker_accepts_submission(WorkerFault::StandardException, false, false),
            "faulted worker rejects submission");

    require(!worker_fault_requires_passthrough(WorkerFault::None), "healthy worker does not require pass-through");
    require(worker_fault_requires_passthrough(WorkerFault::UnknownException),
            "faulted worker requires render pass-through");
    require(worker_result_is_accepted(WorkerFault::None, 9, 9), "current healthy result is accepted");
    require(!worker_result_is_accepted(WorkerFault::None, 8, 9), "generation mismatch rejects stale result");
    require(!worker_result_is_accepted(WorkerFault::StandardException, 9, 9),
            "fault rejects an otherwise current result");
}

void thread_start_and_normal_stop_classification_are_distinct() {
    const WorkerFault normal = contain_worker_operation([] {});
    require(thread_start_fault(normal) == WorkerFault::None, "normal stop or return is not a thread-start fault");
    require(thread_start_fault(contain_worker_operation([] { throw std::runtime_error("test"); })) ==
                WorkerFault::ThreadStartFailure,
            "standard thread-start failure gets the startup classification");
    require(thread_start_fault(contain_worker_operation([] { throw 7; })) == WorkerFault::ThreadStartFailure,
            "unknown thread-start failure gets the startup classification");
}

} // namespace

int main() {
    try {
        contained_operations_have_stable_classification();
        first_fault_wins_permanently();
        worker_fault_remains_authoritative_across_updates();
        faulted_pipeline_rejects_capture_results_and_rendering();
        thread_start_and_normal_stop_classification_are_distinct();
    } catch (const std::exception& error) {
        std::cerr << "worker_fault_containment_tests failed: " << error.what() << '\n';
        return 1;
    }

    std::cout << "worker_fault_containment_tests passed\n";
    return 0;
}
