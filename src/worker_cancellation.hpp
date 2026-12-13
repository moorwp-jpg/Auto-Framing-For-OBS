#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <utility>

namespace autoframing {

class WorkerCancellationTarget {
  public:
    virtual ~WorkerCancellationTarget() = default;
    virtual void request_cancellation() noexcept = 0;
};

// Terminal worker shutdown is independent from settings-reset generations. The coordinator is filter-owned and
// therefore outlives every worker registration. Active targets use shared ownership so cancellation racing with
// unregister cannot observe a destroyed target or a destroyed provider-specific run handle.
class WorkerCancellationCoordinator {
  public:
    class Registration {
      public:
        Registration() = default;
        Registration(Registration&& other) noexcept { move_from(std::move(other)); }
        Registration& operator=(Registration&& other) noexcept {
            if (this != &other) {
                reset();
                move_from(std::move(other));
            }
            return *this;
        }
        Registration(const Registration&) = delete;
        Registration& operator=(const Registration&) = delete;
        ~Registration() { reset(); }

        bool active() const noexcept { return owner_ != nullptr; }
        void reset() noexcept {
            if (owner_ == nullptr)
                return;
            owner_->unregister(registration_id_);
            owner_ = nullptr;
            registration_id_ = 0;
            target_.reset();
        }

      private:
        friend class WorkerCancellationCoordinator;
        Registration(WorkerCancellationCoordinator& owner, uint64_t registration_id,
                     std::shared_ptr<WorkerCancellationTarget> target) noexcept
            : owner_(&owner), registration_id_(registration_id), target_(std::move(target)) {}

        void move_from(Registration&& other) noexcept {
            owner_ = other.owner_;
            registration_id_ = other.registration_id_;
            target_ = std::move(other.target_);
            other.owner_ = nullptr;
            other.registration_id_ = 0;
        }

        WorkerCancellationCoordinator* owner_ = nullptr;
        uint64_t registration_id_ = 0;
        std::shared_ptr<WorkerCancellationTarget> target_;
    };

    bool stop_requested() const noexcept { return stopping_.load(std::memory_order_acquire); }

    void mark_stopping() noexcept { stopping_.store(true, std::memory_order_release); }

    Registration register_active(std::shared_ptr<WorkerCancellationTarget> target) noexcept {
        if (target == nullptr || stop_requested())
            return {};
        try {
            std::lock_guard<std::mutex> lock(mutex_);
            if (stop_requested() || active_target_ != nullptr)
                return {};
            const uint64_t registration_id = next_registration_id_++;
            active_registration_id_ = registration_id;
            active_cancelled_ = false;
            active_target_ = target;
            return Registration(*this, registration_id, std::move(target));
        } catch (...) {
            return {};
        }
    }

    void cancel_active() noexcept {
        std::shared_ptr<WorkerCancellationTarget> target;
        try {
            std::lock_guard<std::mutex> lock(mutex_);
            if (active_target_ == nullptr || active_cancelled_)
                return;
            active_cancelled_ = true;
            target = active_target_;
        } catch (...) {
            return;
        }
        target->request_cancellation();
    }

    void request_stop() noexcept {
        mark_stopping();
        cancel_active();
    }

  private:
    void unregister(uint64_t registration_id) noexcept {
        try {
            std::lock_guard<std::mutex> lock(mutex_);
            if (active_registration_id_ != registration_id)
                return;
            active_target_.reset();
            active_registration_id_ = 0;
            active_cancelled_ = false;
        } catch (...) {
            // Keeping shared ownership until coordinator destruction is safer than exposing a dead target.
        }
    }

    std::atomic<bool> stopping_{false};
    std::mutex mutex_;
    std::shared_ptr<WorkerCancellationTarget> active_target_;
    uint64_t active_registration_id_ = 0;
    uint64_t next_registration_id_ = 1;
    bool active_cancelled_ = false;
};

} // namespace autoframing
