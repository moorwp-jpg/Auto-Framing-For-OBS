#include "callback_exception_containment.hpp"
#include "worker_cancellation.hpp"
#include "worker_fault_containment.hpp"
#include "worker_session_ownership.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <future>
#include <iostream>
#include <memory>
#include <mutex>
#include <new>
#include <stdexcept>
#include <string>
#include <thread>

using namespace autoframing;
using namespace std::chrono_literals;

namespace {

void require(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}

class BlockingTarget final : public WorkerCancellationTarget {
  public:
    explicit BlockingTarget(bool block_cancellation = false) : block_cancellation_(block_cancellation) {}
    ~BlockingTarget() override = default;

    void request_cancellation() noexcept override {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            ++cancel_calls_;
            cancelled_ = true;
        }
        cv_.notify_all();
        if (!block_cancellation_)
            return;
        try {
            std::unique_lock<std::mutex> lock(mutex_);
            cv_.wait(lock, [&] { return cancellation_may_return_; });
        } catch (...) {
        }
    }

    void mark_entered() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            entered_ = true;
        }
        cv_.notify_all();
    }

    void wait_entered() {
        std::unique_lock<std::mutex> lock(mutex_);
        require(cv_.wait_for(lock, 2s, [&] { return entered_; }), "operation did not enter");
    }

    void wait_cancelled() {
        std::unique_lock<std::mutex> lock(mutex_);
        require(cv_.wait_for(lock, 2s, [&] { return cancelled_; }), "cancellation was not delivered");
    }

    void wait_until_cancelled_or_released() {
        std::unique_lock<std::mutex> lock(mutex_);
        require(cv_.wait_for(lock, 2s, [&] { return cancelled_ || operation_may_complete_; }),
                "operation did not complete or cancel");
    }

    void release_operation() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            operation_may_complete_ = true;
        }
        cv_.notify_all();
    }

    void release_cancellation() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            cancellation_may_return_ = true;
        }
        cv_.notify_all();
    }

    int cancel_calls() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return cancel_calls_;
    }

  private:
    const bool block_cancellation_ = false;
    mutable std::mutex mutex_;
    std::condition_variable cv_;
    bool entered_ = false;
    bool cancelled_ = false;
    bool operation_may_complete_ = false;
    bool cancellation_may_return_ = false;
    int cancel_calls_ = 0;
};

void cancellation_registration_races_are_closed() {
    {
        WorkerCancellationCoordinator cancellation;
        cancellation.request_stop();
        auto target = std::make_shared<BlockingTarget>();
        auto registration = cancellation.register_active(target);
        require(!registration.active() && target->cancel_calls() == 0,
                "pre-registration cancellation allowed a live operation");
    }

    for (int iteration = 0; iteration < 128; ++iteration) {
        WorkerCancellationCoordinator cancellation;
        auto target = std::make_shared<BlockingTarget>();
        std::promise<void> release_promise;
        std::shared_future<void> release = release_promise.get_future().share();
        auto registration_future = std::async(std::launch::async, [&] {
            release.wait();
            return cancellation.register_active(target);
        });
        auto cancellation_future = std::async(std::launch::async, [&] {
            release.wait();
            cancellation.request_stop();
        });
        release_promise.set_value();
        auto registration = registration_future.get();
        cancellation_future.get();
        require(cancellation.stop_requested(), "concurrent stop request was lost");
        require(!registration.active() || target->cancel_calls() == 1,
                "registered operation missed concurrent cancellation");
    }

    {
        WorkerCancellationCoordinator cancellation;
        auto target = std::make_shared<BlockingTarget>();
        auto registration = cancellation.register_active(target);
        require(registration.active(), "active operation did not register");
        cancellation.request_stop();
        cancellation.request_stop();
        cancellation.cancel_active();
        require(target->cancel_calls() == 1, "duplicate stop was not idempotent");
    }

    {
        WorkerCancellationCoordinator cancellation;
        auto target = std::make_shared<BlockingTarget>();
        auto registration = cancellation.register_active(target);
        registration.reset();
        cancellation.request_stop();
        require(target->cancel_calls() == 0, "cancellation reached an unregistered operation");
    }

    {
        WorkerCancellationCoordinator cancellation;
        auto target = std::make_shared<BlockingTarget>();
        auto registration = cancellation.register_active(target);
        target->release_operation(); // Models Session::Run returning before unregister.
        cancellation.request_stop();
        require(target->cancel_calls() == 1, "post-run/pre-unregister cancellation was not harmless");
        registration.reset();
    }
}

void unregister_racing_with_cancellation_preserves_target_lifetime() {
    WorkerCancellationCoordinator cancellation;
    auto target = std::make_shared<BlockingTarget>(true);
    std::weak_ptr<BlockingTarget> lifetime = target;
    auto registration = cancellation.register_active(target);
    target.reset();

    auto cancel = std::async(std::launch::async, [&] { cancellation.request_stop(); });
    auto observed = lifetime.lock();
    require(observed != nullptr, "registered target lost shared lifetime");
    observed->wait_cancelled();

    registration.reset();
    require(!lifetime.expired(), "unregister destroyed a target during cancellation");
    observed->release_cancellation();
    observed.reset();
    require(cancel.wait_for(2s) == std::future_status::ready, "cancellation did not unwind");
    cancel.get();
    require(lifetime.expired(), "target lifetime remained after cancellation and unregister");
}

enum class OperationKind { Detector, Pose };

struct LifecycleCounters {
    std::atomic<int> detector_destroyed{0};
    std::atomic<int> pose_destroyed{0};
    std::atomic<int> results{0};
    std::atomic<int> status{0};
    std::atomic<int> metrics{0};
    std::atomic<int> readiness{0};
    std::thread::id worker_thread;
    std::thread::id detector_destroy_thread;
    std::thread::id pose_destroy_thread;
};

struct OwnedSession {
    LifecycleCounters* counters = nullptr;
    bool detector = false;
    ~OwnedSession() {
        if (detector) {
            counters->detector_destroy_thread = std::this_thread::get_id();
            counters->detector_destroyed.fetch_add(1, std::memory_order_relaxed);
        } else {
            counters->pose_destroy_thread = std::this_thread::get_id();
            counters->pose_destroyed.fetch_add(1, std::memory_order_relaxed);
        }
    }
};

class ShutdownHarness {
  public:
    explicit ShutdownHarness(bool start_worker = true) {
        if (start_worker)
            worker_ = std::thread([this] { run(); });
    }
    ~ShutdownHarness() { stop(); }

    bool submit(OperationKind kind) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (cancellation_.stop_requested() || pending_)
            return false;
        pending_kind_ = kind;
        pending_ = true;
        cv_.notify_one();
        return true;
    }

    std::shared_ptr<BlockingTarget> wait_active() {
        std::unique_lock<std::mutex> lock(mutex_);
        require(cv_.wait_for(lock, 2s, [&] { return active_target_ != nullptr; }), "worker operation did not start");
        return active_target_;
    }

    void install_pending_reset() {
        std::lock_guard<std::mutex> lock(mutex_);
        reset_.request(gate_.current_generation(), WorkerSessionReset::DetectorAndPose);
    }

    void pause_before_publication() {
        std::lock_guard<std::mutex> lock(mutex_);
        pause_before_publication_ = true;
    }

    void wait_before_publication() {
        std::unique_lock<std::mutex> lock(mutex_);
        require(cv_.wait_for(lock, 2s, [&] { return before_publication_; }),
                "worker did not reach the pre-publication gate");
    }

    void seed_stale_publications() {
        counters_.results.store(1, std::memory_order_release);
        counters_.status.store(1, std::memory_order_release);
        counters_.metrics.store(1, std::memory_order_release);
        counters_.readiness.store(1, std::memory_order_release);
    }

    bool pending() {
        std::lock_guard<std::mutex> lock(mutex_);
        return pending_ || reset_.pending();
    }

    void stop() {
        if (stopped_.exchange(true, std::memory_order_acq_rel))
            return;
        cancellation_.mark_stopping();
        gate_.invalidate_and_wait();
        {
            std::lock_guard<std::mutex> lock(mutex_);
            pending_ = false;
            reset_.take();
        }
        counters_.results.store(0, std::memory_order_release);
        counters_.status.store(0, std::memory_order_release);
        counters_.metrics.store(0, std::memory_order_release);
        counters_.readiness.store(0, std::memory_order_release);
        cancellation_.cancel_active();
        cv_.notify_one();
        if (worker_.joinable())
            worker_.join();
    }

    WorkerCancellationCoordinator& cancellation() noexcept { return cancellation_; }
    LifecycleCounters& counters() noexcept { return counters_; }

  private:
    void run() {
        counters_.worker_thread = std::this_thread::get_id();
        OwnedSession detector{&counters_, true};
        OwnedSession pose{&counters_, false};
        for (;;) {
            OperationKind kind = OperationKind::Detector;
            {
                std::unique_lock<std::mutex> lock(mutex_);
                cv_.wait(lock, [&] { return cancellation_.stop_requested() || pending_ || reset_.pending(); });
                reset_.take();
                if (cancellation_.stop_requested())
                    return;
                kind = pending_kind_;
                pending_ = false;
            }

            auto target = std::make_shared<BlockingTarget>();
            auto registration = cancellation_.register_active(target);
            if (!registration.active())
                continue;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                active_target_ = target;
            }
            cv_.notify_all();
            target->mark_entered();
            target->wait_until_cancelled_or_released();
            registration.reset();
            {
                std::lock_guard<std::mutex> lock(mutex_);
                active_target_.reset();
            }
            if (cancellation_.stop_requested())
                continue;

            {
                std::unique_lock<std::mutex> lock(mutex_);
                if (pause_before_publication_) {
                    before_publication_ = true;
                    cv_.notify_all();
                    cv_.wait(lock, [&] { return cancellation_.stop_requested(); });
                }
            }
            if (cancellation_.stop_requested())
                continue;

            gate_.publish_if_current(
                gate_.current_generation(), [&] { return cancellation_.stop_requested(); },
                [&] {
                    counters_.results.fetch_add(1, std::memory_order_relaxed);
                    counters_.status.fetch_add(1, std::memory_order_relaxed);
                    counters_.metrics.fetch_add(1, std::memory_order_relaxed);
                    counters_.readiness.fetch_add(kind == OperationKind::Detector ? 1 : 2, std::memory_order_relaxed);
                });
        }
    }

    WorkerCancellationCoordinator cancellation_;
    WorkerPublicationGate gate_;
    WorkerSessionCoordinator reset_;
    std::mutex mutex_;
    std::condition_variable cv_;
    std::thread worker_;
    bool pending_ = false;
    OperationKind pending_kind_ = OperationKind::Detector;
    std::shared_ptr<BlockingTarget> active_target_;
    bool pause_before_publication_ = false;
    bool before_publication_ = false;
    std::atomic<bool> stopped_{false};
    LifecycleCounters counters_;
};

void blocked_detector_and_pose_shutdown_are_safe() {
    for (OperationKind kind : {OperationKind::Detector, OperationKind::Pose}) {
        ShutdownHarness harness;
        require(harness.submit(kind), "operation submission failed");
        auto target = harness.wait_active();
        target->wait_entered();
        harness.stop();
        require(harness.cancellation().stop_requested(), "terminal stop was not monotonic");
        require(target->cancel_calls() == 1, "blocked operation was not cancelled exactly once");
        require(harness.counters().results.load() == 0 && harness.counters().status.load() == 0 &&
                    harness.counters().metrics.load() == 0 && harness.counters().readiness.load() == 0,
                "shutdown published worker state");
        require(harness.counters().detector_destroyed.load() == 1 && harness.counters().pose_destroyed.load() == 1,
                "worker-owned sessions were not destroyed exactly once");
        require(harness.counters().detector_destroy_thread == harness.counters().worker_thread &&
                    harness.counters().pose_destroy_thread == harness.counters().worker_thread,
                "worker-owned sessions were destroyed off the worker thread");
        require(!harness.submit(kind), "stop accepted a new frame");
    }
}

void completion_stop_and_pending_reset_interactions_are_safe() {
    {
        ShutdownHarness harness;
        harness.pause_before_publication();
        require(harness.submit(OperationKind::Detector), "completion-race submission failed");
        auto target = harness.wait_active();
        target->release_operation();
        harness.wait_before_publication();
        harness.stop();
        require(harness.counters().results.load() == 0 && harness.counters().status.load() == 0,
                "completion racing stop published stale state");
    }
    {
        ShutdownHarness harness;
        harness.install_pending_reset();
        harness.stop();
        require(harness.counters().detector_destroyed.load() == 1 && harness.counters().pose_destroyed.load() == 1,
                "pending reset prevented worker-owned destruction");
    }
    {
        ShutdownHarness idle;
        idle.stop();
        require(idle.counters().detector_destroyed.load() == 1 && idle.counters().pose_destroyed.load() == 1,
                "idle shutdown did not destroy sessions");
    }
    {
        ShutdownHarness never_started(false);
        never_started.seed_stale_publications();
        require(never_started.submit(OperationKind::Detector), "never-started worker rejected initial pending frame");
        never_started.install_pending_reset();
        require(never_started.pending(), "never-started worker did not retain pending work before shutdown");
        never_started.stop();
        require(never_started.cancellation().stop_requested(), "never-started shutdown did not become terminal");
        require(!never_started.pending(), "shutdown retained pending frame or reset work");
        require(never_started.counters().results.load() == 0 && never_started.counters().status.load() == 0 &&
                    never_started.counters().metrics.load() == 0 && never_started.counters().readiness.load() == 0,
                "shutdown retained stale publications");
        require(never_started.counters().detector_destroyed.load() == 0 &&
                    never_started.counters().pose_destroyed.load() == 0,
                "never-started shutdown invented sessions");
    }

    const WorkerFault start_failure =
        thread_start_fault(contain_worker_operation([] { throw std::runtime_error("thread start"); }));
    require(start_failure == WorkerFault::ThreadStartFailure,
            "thread-start failure did not preserve the existing fault contract");
}

void expected_cancellation_and_fault_authority_remain_distinct() {
    WorkerCancellationCoordinator cancellation;
    cancellation.request_stop();
    const WorkerFault cancelled_fault = contain_worker_operation([] { throw std::runtime_error("cancelled"); });
    require(!worker_fault_is_reportable(cancelled_fault, cancellation.stop_requested()),
            "expected terminal cancellation became a worker fault");

    const WorkerFault genuine_fault = contain_worker_operation([] { throw std::runtime_error("genuine"); });
    require(worker_fault_is_reportable(genuine_fault, false), "genuine worker exception was suppressed");
    std::atomic<WorkerFault> latch{WorkerFault::None};
    require(latch_first_worker_fault(latch, genuine_fault), "genuine worker exception did not latch");
    require(worker_fault_is_reportable(contain_worker_operation([] { throw std::bad_alloc(); }), false),
            "allocation exception was suppressed outside terminal shutdown");
    require(worker_fault_is_reportable(contain_worker_operation([] { throw 7; }), false),
            "unknown exception was suppressed outside terminal shutdown");

    std::mutex status_mutex;
    std::atomic<bool> pending{true};
    bool faulted = true;
    std::string status;
    require(publish_fault_status_if_requested(
                status_mutex, pending, [&] { return faulted; }, [&] { status = "authoritative fault"; }),
            "fault status did not publish");
    publish_ordinary_status(status_mutex, pending, [&] { return faulted; }, [&] { status = "running"; });
    require(pending.load(std::memory_order_acquire), "ordinary status did not rearm fault publication");
    require(publish_fault_status_if_requested(
                status_mutex, pending, [&] { return faulted; }, [&] { status = "authoritative fault"; }) &&
                status == "authoritative fault",
            "fault authority was not restored");
}

void reset_coalescing_and_repeated_lifecycle_remain_safe() {
    WorkerSessionCoordinator reset;
    reset.request(2, WorkerSessionReset::None);
    reset.request(4, WorkerSessionReset::PoseOnly);
    reset.request(3, WorkerSessionReset::DetectorAndPose);
    const WorkerSessionRequest request = reset.take();
    require(request.pending && request.generation == 4 && request.reset == WorkerSessionReset::DetectorAndPose,
            "PR #25 reset coalescing regressed");

    for (int iteration = 0; iteration < 40; ++iteration) {
        ShutdownHarness harness;
        require(harness.submit(iteration % 2 == 0 ? OperationKind::Detector : OperationKind::Pose),
                "repeated lifecycle submission failed");
        auto target = harness.wait_active();
        target->wait_entered();
        harness.stop();
        require(target->cancel_calls() == 1 && harness.counters().detector_destroyed.load() == 1 &&
                    harness.counters().pose_destroyed.load() == 1,
                "repeated lifecycle did not cancel and join cleanly");
    }
}

} // namespace

int main() {
    try {
        cancellation_registration_races_are_closed();
        unregister_racing_with_cancellation_preserves_target_lifetime();
        blocked_detector_and_pose_shutdown_are_safe();
        completion_stop_and_pending_reset_interactions_are_safe();
        expected_cancellation_and_fault_authority_remain_distinct();
        reset_coalescing_and_repeated_lifecycle_remain_safe();
    } catch (const std::exception& error) {
        std::cerr << "worker_cancellation_tests failed: " << error.what() << '\n';
        return 1;
    }
    std::cout << "worker_cancellation_tests passed\n";
    return 0;
}
