#include "callback_exception_containment.hpp"
#include "worker_fault_containment.hpp"
#include "worker_session_ownership.hpp"

#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

using namespace autoframing;
using namespace std::chrono_literals;

#undef assert
#define assert(condition) ((condition) ? static_cast<void>(0) : std::abort())

namespace {

class BlockPoint {
  public:
    void arm() {
        std::lock_guard<std::mutex> lock(mutex_);
        armed_ = true;
        entered_ = false;
        released_ = false;
    }

    void arrive_and_wait() {
        std::unique_lock<std::mutex> lock(mutex_);
        if (!armed_)
            return;
        entered_ = true;
        cv_.notify_all();
        cv_.wait(lock, [&] { return released_; });
        armed_ = false;
    }

    void wait_until_entered() {
        std::unique_lock<std::mutex> lock(mutex_);
        assert(cv_.wait_for(lock, 2s, [&] { return entered_; }));
    }

    void release() {
        std::lock_guard<std::mutex> lock(mutex_);
        released_ = true;
        cv_.notify_all();
    }

  private:
    std::mutex mutex_;
    std::condition_variable cv_;
    bool armed_ = false;
    bool entered_ = false;
    bool released_ = false;
};

struct Counters {
    std::atomic<int> detector_created{0};
    std::atomic<int> detector_destroyed{0};
    std::atomic<int> pose_created{0};
    std::atomic<int> pose_destroyed{0};
};

struct FakeSession {
    FakeSession(std::atomic<int>& created, std::atomic<int>& destroyed) : destroyed_(destroyed) { ++created; }
    ~FakeSession() { ++destroyed_; }
    std::atomic<int>& destroyed_;
};

struct FrameCommand {
    uint64_t generation = 0;
    std::string detector_signature;
    std::string pose_signature;
    bool run_pose = false;
};

struct PublishedState {
    bool detector_available = false;
    bool normal_status = false;
    int detector_metrics = 0;
    std::string detector_identity;
    bool pose_ready = false;
    int pose_metrics = 0;
    bool pose_anchor = false;
    std::string pose_status;
    int controls_applied_at_detector = 0;
};

class OwnershipHarness {
  public:
    OwnershipHarness() : worker_([this] { run(); }) {}

    ~OwnershipHarness() { stop(); }

    uint64_t generation() const noexcept { return gate_.current_generation(); }

    void submit(std::string detector_signature, std::string pose_signature = {}, bool run_pose = false) {
        auto transition = transitions_.acquire();
        const uint64_t submitted_generation = generation();
        assert(transition.generation_ready(submitted_generation));
        std::lock_guard<std::mutex> lock(command_mutex_);
        command_ = {submitted_generation, std::move(detector_signature), std::move(pose_signature), run_pose};
        frame_pending_ = true;
        command_cv_.notify_one();
    }

    uint64_t reset(WorkerSessionReset reset) {
        auto transition = transitions_.acquire();
        const uint64_t next = gate_.invalidate_and_wait();
        {
            std::lock_guard<std::mutex> lock(command_mutex_);
            frame_pending_ = false;
            coordinator_.request(next, reset);
        }
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            published_ = {};
        }
        transition.publish_ready(next);
        command_cv_.notify_one();
        return next;
    }

    void stop() {
        {
            std::lock_guard<std::mutex> lock(command_mutex_);
            if (stopped_)
                return;
            stop_ = true;
        }
        detector_block.release();
        pose_block.release();
        command_cv_.notify_one();
        if (worker_.joinable())
            worker_.join();
        stopped_ = true;
    }

    void wait_detector_attempts(int expected) {
        wait_for([&] { return detector_attempts_ >= expected; });
    }
    void wait_pose_attempts(int expected) {
        wait_for([&] { return pose_attempts_ >= expected; });
    }
    void wait_controls(int expected) {
        wait_for([&] { return controls_applied_ >= expected; });
    }

    PublishedState published() const {
        std::lock_guard<std::mutex> lock(state_mutex_);
        return published_;
    }

    Counters counters;
    BlockPoint detector_block;
    BlockPoint pose_block;

  private:
    template <typename Predicate> void wait_for(Predicate&& predicate) {
        std::unique_lock<std::mutex> lock(state_mutex_);
        assert(state_cv_.wait_for(lock, 2s, std::forward<Predicate>(predicate)));
    }

    void run() {
        std::unique_ptr<FakeSession> detector;
        std::unique_ptr<FakeSession> pose;
        std::string detector_signature;
        std::string pose_signature;

        for (;;) {
            FrameCommand command;
            WorkerSessionRequest request;
            bool have_frame = false;
            {
                std::unique_lock<std::mutex> lock(command_mutex_);
                command_cv_.wait(lock, [&] { return stop_ || frame_pending_ || coordinator_.pending(); });
                request = coordinator_.take();
                if (stop_)
                    return;
                if (frame_pending_) {
                    command = command_;
                    frame_pending_ = false;
                    have_frame = true;
                }
            }

            if (request.pending) {
                if (request.reset == WorkerSessionReset::DetectorAndPose) {
                    detector.reset();
                    detector_signature.clear();
                    pose.reset();
                    pose_signature.clear();
                } else if (request.reset == WorkerSessionReset::PoseOnly) {
                    pose.reset();
                    pose_signature.clear();
                }
                {
                    std::lock_guard<std::mutex> lock(state_mutex_);
                    ++controls_applied_;
                }
                state_cv_.notify_all();
            }
            if (!have_frame || command.generation != generation())
                continue;

            if (!detector || detector_signature != command.detector_signature) {
                detector = std::make_unique<FakeSession>(counters.detector_created, counters.detector_destroyed);
                detector_signature = command.detector_signature;
            }
            detector_block.arrive_and_wait();
            gate_.publish_if_current(
                command.generation, [] { return false; },
                [&] {
                    std::lock_guard<std::mutex> lock(state_mutex_);
                    published_.detector_available = true;
                    published_.normal_status = true;
                    ++published_.detector_metrics;
                    published_.detector_identity = detector_signature;
                    published_.controls_applied_at_detector = controls_applied_;
                });
            {
                std::lock_guard<std::mutex> lock(state_mutex_);
                ++detector_attempts_;
            }
            state_cv_.notify_all();
            if (command.generation != generation() || !command.run_pose)
                continue;

            if (!pose || pose_signature != command.pose_signature) {
                pose = std::make_unique<FakeSession>(counters.pose_created, counters.pose_destroyed);
                pose_signature = command.pose_signature;
            }
            pose_block.arrive_and_wait();
            gate_.publish_if_current(
                command.generation, [] { return false; },
                [&] {
                    std::lock_guard<std::mutex> lock(state_mutex_);
                    published_.pose_ready = true;
                    ++published_.pose_metrics;
                    published_.pose_anchor = true;
                    published_.pose_status = pose_signature;
                });
            {
                std::lock_guard<std::mutex> lock(state_mutex_);
                ++pose_attempts_;
            }
            state_cv_.notify_all();
        }
    }

    WorkerPublicationGate gate_;
    SettingsTransitionCoordinator transitions_;
    WorkerSessionCoordinator coordinator_;
    mutable std::mutex command_mutex_;
    std::condition_variable command_cv_;
    bool stop_ = false;
    bool stopped_ = false;
    bool frame_pending_ = false;
    FrameCommand command_;
    std::thread worker_;

    mutable std::mutex state_mutex_;
    std::condition_variable state_cv_;
    PublishedState published_;
    int detector_attempts_ = 0;
    int pose_attempts_ = 0;
    int controls_applied_ = 0;
};

void settings_transition_interleavings_are_coherent() {
    SettingsTransitionCoordinator transitions;
    WorkerPublicationGate gate;
    WorkerSessionCoordinator controls;
    std::mutex worker_mutex;
    bool pending_frame = false;
    uint64_t pending_generation = 0;
    uint64_t last_submit = 0;
    bool reset_installed = false;

    std::promise<void> invalidated_promise;
    std::shared_future<void> invalidated = invalidated_promise.get_future().share();
    std::promise<void> release_reset_promise;
    std::shared_future<void> release_reset = release_reset_promise.get_future().share();
    auto update = std::async(std::launch::async, [&] {
        auto transition = transitions.acquire();
        const uint64_t generation = gate.invalidate_without_wait();
        invalidated_promise.set_value();
        release_reset.wait();
        {
            std::lock_guard<std::mutex> lock(worker_mutex);
            pending_frame = false;
            pending_generation = 0;
            controls.request(generation, WorkerSessionReset::PoseOnly);
            reset_installed = true;
        }
        transition.publish_ready(generation);
        return generation;
    });

    invalidated.wait();
    auto tick = std::async(std::launch::async, [&] {
        auto transition = transitions.acquire();
        const uint64_t generation = gate.current_generation();
        std::lock_guard<std::mutex> lock(worker_mutex);
        if (transition.generation_ready(generation) && controls.permits_frame_generation(generation)) {
            pending_frame = true;
            pending_generation = generation;
            last_submit = 1;
        }
        return reset_installed;
    });
    assert(tick.wait_for(50ms) == std::future_status::timeout);
    {
        std::lock_guard<std::mutex> lock(worker_mutex);
        assert(!pending_frame && !reset_installed && last_submit == 0);
    }
    release_reset_promise.set_value();
    const uint64_t current_generation = update.get();
    assert(tick.get());
    {
        std::lock_guard<std::mutex> lock(worker_mutex);
        assert(pending_frame && pending_generation == current_generation && last_submit == 1);
    }

    // A settings/generation snapshot taken before a completed transition cannot occupy the pending slot afterward.
    uint64_t old_generation = 0;
    {
        auto transition = transitions.acquire();
        old_generation = gate.current_generation();
        assert(transition.generation_ready(old_generation));
    }
    {
        auto transition = transitions.acquire();
        const uint64_t generation = gate.invalidate_without_wait();
        std::lock_guard<std::mutex> lock(worker_mutex);
        pending_frame = false;
        pending_generation = 0;
        last_submit = 0;
        controls.request(generation, WorkerSessionReset::DetectorAndPose);
        transition.publish_ready(generation);
    }
    {
        auto transition = transitions.acquire();
        std::lock_guard<std::mutex> lock(worker_mutex);
        const bool accepts_old = transition.generation_ready(old_generation) &&
                                 old_generation == gate.current_generation() &&
                                 controls.permits_frame_generation(old_generation);
        assert(!accepts_old && !pending_frame && pending_generation == 0 && last_submit == 0);
    }
}

void tracker_and_concurrent_updates_are_serialized() {
    SettingsTransitionCoordinator transitions;
    WorkerPublicationGate gate;
    WorkerSessionCoordinator controls;
    std::mutex worker_mutex;
    int settings_version = 0;
    int tracker_version = 0;
    int runtime_version = 0;
    std::atomic<bool> tick_processed{false};

    std::promise<void> first_invalidated_promise;
    std::shared_future<void> first_invalidated = first_invalidated_promise.get_future().share();
    std::promise<void> release_first_promise;
    std::shared_future<void> release_first = release_first_promise.get_future().share();
    auto first = std::async(std::launch::async, [&] {
        auto transition = transitions.acquire();
        settings_version = 1;
        const uint64_t generation = gate.invalidate_without_wait();
        first_invalidated_promise.set_value();
        release_first.wait();
        tracker_version = 1;
        runtime_version = 1;
        {
            std::lock_guard<std::mutex> lock(worker_mutex);
            controls.request(generation, WorkerSessionReset::PoseOnly);
        }
        transition.publish_ready(generation);
        return generation;
    });

    first_invalidated.wait();
    auto tick = std::async(std::launch::async, [&] {
        auto transition = transitions.acquire();
        assert(transition.generation_ready(gate.current_generation()));
        assert(settings_version == tracker_version && tracker_version == runtime_version);
        tick_processed.store(true, std::memory_order_release);
    });
    assert(tick.wait_for(50ms) == std::future_status::timeout);
    assert(!tick_processed.load(std::memory_order_acquire));

    std::promise<void> second_started_promise;
    std::shared_future<void> second_started = second_started_promise.get_future().share();
    auto second = std::async(std::launch::async, [&] {
        second_started_promise.set_value();
        auto transition = transitions.acquire();
        settings_version = 2;
        const uint64_t generation = gate.invalidate_without_wait();
        tracker_version = 2;
        runtime_version = 2;
        {
            std::lock_guard<std::mutex> lock(worker_mutex);
            controls.request(generation, WorkerSessionReset::DetectorAndPose);
        }
        transition.publish_ready(generation);
        return generation;
    });
    second_started.wait();
    release_first_promise.set_value();
    first.get();
    tick.get();
    const uint64_t final_generation = second.get();

    auto transition = transitions.acquire();
    assert(transition.generation_ready(final_generation));
    assert(settings_version == 2 && tracker_version == 2 && runtime_version == 2);
    std::lock_guard<std::mutex> lock(worker_mutex);
    const WorkerSessionRequest request = controls.take();
    assert(request.pending && request.generation == final_generation &&
           request.reset == WorkerSessionReset::DetectorAndPose);
}

void detector_reset_is_nonblocking_and_stale_safe() {
    OwnershipHarness harness;
    harness.detector_block.arm();
    harness.submit("detector-a");
    harness.detector_block.wait_until_entered();

    auto reset = std::async(std::launch::async, [&] { return harness.reset(WorkerSessionReset::DetectorAndPose); });
    assert(reset.wait_for(1s) == std::future_status::ready);
    const uint64_t current = reset.get();
    assert(current == harness.generation());
    PublishedState state = harness.published();
    assert(!state.detector_available && !state.normal_status && state.detector_metrics == 0 &&
           state.detector_identity.empty());

    harness.detector_block.release();
    harness.wait_detector_attempts(1);
    state = harness.published();
    assert(!state.detector_available && !state.normal_status && state.detector_metrics == 0 &&
           state.detector_identity.empty());

    harness.submit("detector-b");
    harness.wait_detector_attempts(2);
    state = harness.published();
    assert(state.detector_available && state.normal_status && state.detector_metrics == 1 &&
           state.detector_identity == "detector-b");
    assert(state.controls_applied_at_detector >= 1);
}

void pose_reset_is_nonblocking_and_stale_safe() {
    OwnershipHarness harness;
    harness.pose_block.arm();
    harness.submit("detector-a", "pose-a", true);
    harness.pose_block.wait_until_entered();

    auto reset = std::async(std::launch::async, [&] { return harness.reset(WorkerSessionReset::PoseOnly); });
    assert(reset.wait_for(1s) == std::future_status::ready);
    reset.get();
    harness.pose_block.release();
    harness.wait_pose_attempts(1);
    const PublishedState stale = harness.published();
    assert(!stale.pose_ready && stale.pose_metrics == 0 && !stale.pose_anchor && stale.pose_status.empty());

    harness.submit("detector-a", "pose-b", true);
    harness.wait_pose_attempts(2);
    const PublishedState current = harness.published();
    assert(current.pose_ready && current.pose_metrics == 1 && current.pose_anchor && current.pose_status == "pose-b");
    assert(harness.counters.detector_created == 1);
    assert(harness.counters.pose_created == 2);
}

void disable_during_inference_returns_before_old_work() {
    OwnershipHarness harness;
    harness.detector_block.arm();
    harness.submit("enabled-detector");
    harness.detector_block.wait_until_entered();

    auto disable = std::async(std::launch::async, [&] { return harness.reset(WorkerSessionReset::DetectorAndPose); });
    assert(disable.wait_for(1s) == std::future_status::ready);
    disable.get();
    harness.detector_block.release();
    harness.wait_detector_attempts(1);
    const PublishedState state = harness.published();
    assert(!state.detector_available && !state.normal_status && state.detector_metrics == 0 &&
           state.detector_identity.empty());
}

void reset_strength_reuse_and_worker_destruction() {
    WorkerSessionCoordinator coordinator;
    coordinator.request(2, WorkerSessionReset::PoseOnly);
    coordinator.request(4, WorkerSessionReset::None);
    coordinator.request(3, WorkerSessionReset::DetectorAndPose);
    const WorkerSessionRequest coalesced = coordinator.take();
    assert(coalesced.pending && coalesced.generation == 4 && coalesced.reset == WorkerSessionReset::DetectorAndPose &&
           !coordinator.pending());

    OwnershipHarness harness;
    harness.submit("detector", "pose", true);
    harness.wait_pose_attempts(1);
    harness.submit("detector", "pose", true);
    harness.wait_pose_attempts(2);
    assert(harness.counters.detector_created == 1 && harness.counters.pose_created == 1);

    harness.reset(WorkerSessionReset::None);
    harness.wait_controls(1);
    harness.submit("detector", "pose", true);
    harness.wait_pose_attempts(3);
    assert(harness.counters.detector_created == 1 && harness.counters.pose_created == 1);

    harness.reset(WorkerSessionReset::PoseOnly);
    harness.wait_controls(2);
    assert(harness.counters.detector_destroyed == 0 && harness.counters.pose_destroyed == 1);
    harness.submit("detector", "pose", true);
    harness.wait_pose_attempts(4);
    assert(harness.counters.detector_created == 1 && harness.counters.pose_created == 2);

    harness.reset(WorkerSessionReset::DetectorAndPose);
    harness.wait_controls(3);
    assert(harness.counters.detector_destroyed == 1 && harness.counters.pose_destroyed == 2);
    harness.stop();
    assert(harness.counters.detector_destroyed == harness.counters.detector_created);
    assert(harness.counters.pose_destroyed == harness.counters.pose_created);
}

void unchanged_fault_and_shutdown_interactions_are_safe() {
    SettingsTransitionCoordinator transitions;
    WorkerPublicationGate gate;
    WorkerSessionCoordinator controls;
    std::atomic<WorkerFault> worker_fault{WorkerFault::None};
    std::atomic<CallbackFaultCode> callback_fault{no_callback_fault};

    // An unchanged update republishes the already-ready generation without creating a reset request.
    {
        auto transition = transitions.acquire();
        const uint64_t unchanged_generation = gate.current_generation();
        assert(transition.generation_ready(unchanged_generation));
        transition.publish_ready(unchanged_generation);
        assert(!controls.pending());
        assert(filter_accepts_submission(worker_fault.load(), callback_fault.load(), false, false));
    }

    // A fault can arrive while a transition is active. Ready publication cannot clear the permanent fail-stop state,
    // and a later ordinary transition cannot restore submission or rendering.
    {
        auto transition = transitions.acquire();
        const uint64_t faulted_generation = gate.invalidate_without_wait();
        assert(latch_first_worker_fault(worker_fault, WorkerFault::StandardException));
        controls.request(faulted_generation, WorkerSessionReset::DetectorAndPose);
        transition.publish_ready(faulted_generation);
    }
    assert(filter_fault_requires_passthrough(worker_fault.load(), callback_fault.load()));
    assert(!filter_accepts_submission(worker_fault.load(), callback_fault.load(), false, false));
    {
        auto transition = transitions.acquire();
        const uint64_t later_generation = gate.invalidate_without_wait();
        transition.publish_ready(later_generation);
        assert(transition.generation_ready(later_generation));
    }
    assert(worker_fault.load() == WorkerFault::StandardException);
    assert(filter_fault_requires_passthrough(worker_fault.load(), callback_fault.load()));
    assert(!filter_accepts_submission(worker_fault.load(), callback_fault.load(), false, false));

    // Stop remains authoritative with a coalesced reset outstanding, and joining a harness with an unconsumed reset is
    // safe.
    assert(!filter_accepts_submission(WorkerFault::None, no_callback_fault, true, false));
    {
        OwnershipHarness harness;
        harness.reset(WorkerSessionReset::PoseOnly);
        harness.stop();
    }
}

void fault_and_thread_start_contracts_remain_authoritative() {
    std::atomic<WorkerFault> worker_fault{WorkerFault::None};
    assert(latch_first_worker_fault(worker_fault, WorkerFault::StandardException));
    assert(!latch_first_worker_fault(worker_fault, WorkerFault::UnknownException));
    assert(filter_fault_requires_passthrough(worker_fault.load(), no_callback_fault));
    assert(!filter_result_is_accepted(worker_fault.load(), no_callback_fault, 4, 4));
    assert(!filter_accepts_submission(worker_fault.load(), no_callback_fault, false, false));

    std::atomic<CallbackFaultCode> callback_fault{no_callback_fault};
    assert(
        latch_first_callback_fault(callback_fault, CallbackBoundary::VideoTick, CallbackExceptionClass::BadAllocation));
    assert(!latch_first_callback_fault(callback_fault, CallbackBoundary::Update,
                                       CallbackExceptionClass::UnknownException));
    assert(filter_fault_requires_passthrough(WorkerFault::None, callback_fault.load()));

    assert(thread_start_fault(WorkerFault::StandardException) == WorkerFault::ThreadStartFailure);
    assert(thread_start_fault(WorkerFault::None) == WorkerFault::None);

    std::mutex status_mutex;
    std::atomic<bool> pending{true};
    bool fault_active = true;
    std::string status;
    assert(publish_fault_status_if_requested(
        status_mutex, pending, [&] { return fault_active; }, [&] { status = "authoritative fault"; }));
    publish_ordinary_status(status_mutex, pending, [&] { return fault_active; }, [&] { status = "running"; });
    assert(pending.load());
    assert(publish_fault_status_if_requested(
        status_mutex, pending, [&] { return fault_active; }, [&] { status = "authoritative fault"; }));
    assert(status == "authoritative fault" && !pending.load());
}

} // namespace

int main() {
    settings_transition_interleavings_are_coherent();
    tracker_and_concurrent_updates_are_serialized();
    detector_reset_is_nonblocking_and_stale_safe();
    pose_reset_is_nonblocking_and_stale_safe();
    disable_during_inference_returns_before_old_work();
    reset_strength_reuse_and_worker_destruction();
    unchanged_fault_and_shutdown_interactions_are_safe();
    fault_and_thread_start_contracts_remain_authoritative();
    return 0;
}
