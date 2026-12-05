#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <utility>

namespace autoframing {

enum class WorkerSessionReset : uint8_t {
    None = 0,
    PoseOnly = 1,
    DetectorAndPose = 2,
};

struct WorkerSessionRequest {
    uint64_t generation = 0;
    WorkerSessionReset reset = WorkerSessionReset::None;
    bool pending = false;
};

// This small state object is protected by the filter's worker mutex. Keeping synchronization external lets a reset
// request and the bounded pending-frame slot be updated atomically and observed by one condition-variable wait.
class WorkerSessionCoordinator {
  public:
    void request(uint64_t generation, WorkerSessionReset reset) noexcept {
        pending_ = true;
        if (generation > generation_)
            generation_ = generation;
        if (static_cast<uint8_t>(reset) > static_cast<uint8_t>(reset_))
            reset_ = reset;
    }

    bool pending() const noexcept { return pending_; }

    bool permits_frame_generation(uint64_t generation) const noexcept { return !pending_ || generation_ <= generation; }

    WorkerSessionRequest take() noexcept {
        const WorkerSessionRequest result{generation_, reset_, pending_};
        pending_ = false;
        generation_ = 0;
        reset_ = WorkerSessionReset::None;
        return result;
    }

  private:
    uint64_t generation_ = 0;
    WorkerSessionReset reset_ = WorkerSessionReset::None;
    bool pending_ = false;
};

// Generation invalidation is release/acquire: callback-owned reset state is made visible before current-generation
// work can be accepted. The publication mutex is never held during model resolution, construction, destruction, or
// inference. invalidate_and_wait() is therefore only a short barrier behind a publication already committing.
class WorkerPublicationGate {
  public:
    uint64_t current_generation() const noexcept { return generation_.load(std::memory_order_acquire); }

    uint64_t invalidate_without_wait() noexcept { return generation_.fetch_add(1, std::memory_order_acq_rel) + 1; }

    uint64_t invalidate_and_wait() {
        const uint64_t generation = invalidate_without_wait();
        wait_for_publications();
        return generation;
    }

    void wait_for_publications() { std::lock_guard<std::mutex> lock(publication_mutex_); }

    template <typename Faulted, typename Publisher>
    bool publish_if_current(uint64_t generation, Faulted&& faulted, Publisher&& publisher) {
        std::lock_guard<std::mutex> lock(publication_mutex_);
        if (generation != generation_.load(std::memory_order_acquire) || faulted())
            return false;
        std::forward<Publisher>(publisher)();
        return true;
    }

  private:
    std::atomic<uint64_t> generation_{1};
    std::mutex publication_mutex_;
};

// Serializes a complete callback-owned settings transition against tick-side state processing and submission. The
// guard never participates in worker inference/session ownership. A generation is usable only after its reset state and
// worker control request have been installed and publish_ready() has completed while holding the guard.
class SettingsTransitionCoordinator {
  public:
    class Guard {
      public:
        Guard(Guard&&) noexcept = default;
        Guard& operator=(Guard&&) noexcept = default;
        Guard(const Guard&) = delete;
        Guard& operator=(const Guard&) = delete;

        bool generation_ready(uint64_t generation) const noexcept {
            return owner_ != nullptr && owner_->ready_generation_ == generation;
        }

        void publish_ready(uint64_t generation) noexcept { owner_->ready_generation_ = generation; }

      private:
        friend class SettingsTransitionCoordinator;
        explicit Guard(SettingsTransitionCoordinator& owner) : owner_(&owner), lock_(owner.mutex_) {}

        SettingsTransitionCoordinator* owner_ = nullptr;
        std::unique_lock<std::mutex> lock_;
    };

    Guard acquire() { return Guard(*this); }

  private:
    std::mutex mutex_;
    uint64_t ready_generation_ = 1;
};

} // namespace autoframing
