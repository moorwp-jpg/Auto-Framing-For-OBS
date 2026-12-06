#pragma once

#include <memory>
#include <mutex>
#include <stdexcept>
#include <utility>

namespace autoframing {

template <typename T> class ProcessWideResource {
  public:
    ProcessWideResource() = default;
    ProcessWideResource(const ProcessWideResource&) = delete;
    ProcessWideResource& operator=(const ProcessWideResource&) = delete;
    ProcessWideResource(ProcessWideResource&&) = delete;
    ProcessWideResource& operator=(ProcessWideResource&&) = delete;

    template <typename Factory> std::shared_ptr<T> acquire(Factory&& factory) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (released_)
            throw std::runtime_error("Process-wide resource has been released");

        if (!resource_) {
            auto created = std::forward<Factory>(factory)();
            if (!created)
                throw std::runtime_error("Process-wide resource factory returned null");
            resource_ = std::move(created);
        }
        return resource_;
    }

    bool release() noexcept {
        std::shared_ptr<T> resource;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            released_ = true;
            resource = std::move(resource_);
        }
        return static_cast<bool>(resource);
    }

    bool released() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return released_;
    }

  private:
    mutable std::mutex mutex_;
    std::shared_ptr<T> resource_;
    bool released_ = false;
};

} // namespace autoframing
