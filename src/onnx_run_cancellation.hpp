#pragma once

#include "worker_cancellation.hpp"

#include <onnxruntime_cxx_api.h>

#include <atomic>
#include <memory>

namespace autoframing {

class OnnxRunCancellationTarget final : public WorkerCancellationTarget {
  public:
    Ort::RunOptions& run_options() noexcept { return run_options_; }
    bool termination_requested() const noexcept { return termination_requested_.load(std::memory_order_acquire); }
    bool termination_delivered() const noexcept { return termination_delivered_.load(std::memory_order_acquire); }

    void request_cancellation() noexcept override {
        termination_requested_.store(true, std::memory_order_release);
        try {
            run_options_.SetTerminate();
            termination_delivered_.store(true, std::memory_order_release);
        } catch (...) {
        }
    }

  private:
    Ort::RunOptions run_options_;
    std::atomic<bool> termination_requested_{false};
    std::atomic<bool> termination_delivered_{false};
};

// One scope owns one RunOptions and at most one Session::Run. Registration is destroyed before the target, while the
// coordinator may retain shared ownership until an in-flight cancellation call has returned.
class OnnxRunCancellationScope {
  public:
    explicit OnnxRunCancellationScope(WorkerCancellationCoordinator* coordinator)
        : coordinator_(coordinator), target_(std::make_shared<OnnxRunCancellationTarget>()),
          registration_(coordinator != nullptr ? coordinator->register_active(target_)
                                               : WorkerCancellationCoordinator::Registration{}) {}

    bool can_run() const noexcept {
        return coordinator_ == nullptr || (registration_.active() && !coordinator_->stop_requested());
    }
    bool cancellation_requested() const noexcept { return coordinator_ != nullptr && coordinator_->stop_requested(); }
    Ort::RunOptions& run_options() noexcept { return target_->run_options(); }

  private:
    WorkerCancellationCoordinator* coordinator_ = nullptr;
    std::shared_ptr<OnnxRunCancellationTarget> target_;
    WorkerCancellationCoordinator::Registration registration_;
};

} // namespace autoframing
