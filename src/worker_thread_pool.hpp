#pragma once

#include "worker_fault_containment.hpp"

#include <algorithm>
#include <condition_variable>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace autoframing {

// A lease covers one whole job, including destruction of its callable. Joining releases the lease, not the OS thread.
// The pool must outlive its handles. Like std::thread, a joinable handle must be joined before
// destruction/reassignment.
class WorkerThreadPool {
    struct Job {
        explicit Job(std::function<void()> operation) : operation(std::move(operation)) {}
        std::function<void()> operation;
        std::mutex mutex;
        std::condition_variable cv;
        bool complete = false;
        WorkerFault fault = WorkerFault::None;
    };

    struct Worker {
        std::mutex mutex;
        std::condition_variable cv;
        std::shared_ptr<Job> pending;
        bool stopping = false;
        bool leased = false; // Protected only by the pool mutex.
        std::thread thread;
    };

  public:
    class Handle {
      public:
        Handle() = default;
        Handle(Handle&& other) noexcept { move_from(std::move(other)); }
        Handle& operator=(Handle&& other) noexcept {
            if (this != &other) {
                if (joinable())
                    std::terminate();
                move_from(std::move(other));
            }
            return *this;
        }
        Handle(const Handle&) = delete;
        Handle& operator=(const Handle&) = delete;
        ~Handle() {
            if (joinable())
                std::terminate();
        }

        bool joinable() const noexcept { return pool_ != nullptr; }

        // Job exceptions are contained on the worker and returned as a classification; they never escape this wait.
        // Synchronization/misuse errors still throw, preserving the filter's existing exceptional join fallback.
        WorkerFault join() {
            if (!joinable())
                throw std::system_error(std::make_error_code(std::errc::invalid_argument));
            if (worker_->thread.get_id() == std::this_thread::get_id())
                throw std::system_error(std::make_error_code(std::errc::resource_deadlock_would_occur));
            WorkerFault fault;
            {
                std::unique_lock<std::mutex> lock(job_->mutex);
                job_->cv.wait(lock, [&] { return job_->complete; });
                fault = job_->fault;
            }
            pool_->release_worker(worker_);
            job_.reset();
            pool_ = nullptr;
            worker_ = nullptr;
            return fault;
        }

      private:
        friend class WorkerThreadPool;
        Handle(WorkerThreadPool& pool, Worker& worker, std::shared_ptr<Job> job) noexcept
            : pool_(&pool), worker_(&worker), job_(std::move(job)) {}
        void move_from(Handle&& other) noexcept {
            pool_ = std::exchange(other.pool_, nullptr);
            worker_ = std::exchange(other.worker_, nullptr);
            job_ = std::move(other.job_);
        }
        WorkerThreadPool* pool_ = nullptr;
        Worker* worker_ = nullptr;
        std::shared_ptr<Job> job_;
    };

    WorkerThreadPool() = default;
    WorkerThreadPool(const WorkerThreadPool&) = delete;
    WorkerThreadPool& operator=(const WorkerThreadPool&) = delete;
    ~WorkerThreadPool() noexcept {
        // Destruction requires all handles joined and no concurrent pool operations, just as filter destruction does.
        try {
            if (!shutdown())
                std::terminate();
        } catch (...) {
            std::terminate();
        }
    }

    Handle start(std::function<void()> operation) {
        auto job = std::make_shared<Job>(std::move(operation));
        Worker* worker;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            require_running();
            worker = reserve_idle_worker();
        }
        bool created = false;
        if (worker == nullptr) {
            auto candidate = std::make_unique<Worker>();
            std::lock_guard<std::mutex> lock(mutex_);
            require_running();
            worker = reserve_idle_worker(); // A concurrent join may have supplied an idle worker.
            if (worker == nullptr) {
                worker = candidate.get();
                worker->leased = true;
                workers_.push_back(std::move(candidate));
                created = true;
            }
        }
        if (created) {
            // No pool mutex during thread startup (which may wait internally). The lease makes shutdown return busy.
            try {
                worker->thread = std::thread([worker] { worker_loop(*worker); });
            } catch (...) {
                std::lock_guard<std::mutex> lock(mutex_);
                workers_.erase(std::find_if(workers_.begin(), workers_.end(),
                                            [worker](const auto& entry) { return entry.get() == worker; }));
                throw; // In particular, preserve std::thread creation failure for the existing startup fault latch.
            }
        }
        try {
            std::lock_guard<std::mutex> lock(worker->mutex);
            worker->pending = job;
        } catch (...) {
            release_worker(worker);
            throw;
        }
        worker->cv.notify_one();
        return Handle(*this, *worker, std::move(job));
    }

    // Successful shutdown stops admission and joins every parked thread, with no pool mutex held during waits.
    // Busy (running OR completed-but-unjoined leases, startup, or concurrent shutdown) returns false immediately.
    // A busy rejection leaves admission unchanged. Join all handles, then call shutdown again. A job can therefore
    // call shutdown without self-deadlocking. No thread is cancelled/detached or filter job implicitly joined here.
    bool shutdown() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (shutdown_complete_)
                return true;
            if (shutting_down_ ||
                std::any_of(workers_.begin(), workers_.end(), [](const auto& worker) { return worker->leased; }))
                return false;
            stopped_ = true;
            shutting_down_ = true;
        }
        try {
            for (auto& worker : workers_) {
                {
                    std::lock_guard<std::mutex> lock(worker->mutex);
                    worker->stopping = true;
                }
                worker->cv.notify_one();
            }
            for (auto& worker : workers_) {
                if (worker->thread.joinable())
                    worker->thread.join();
            }
        } catch (...) {
            std::lock_guard<std::mutex> lock(mutex_);
            shutting_down_ = false;
            throw;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        shutting_down_ = false;
        shutdown_complete_ = true;
        return true;
    }

    size_t idle_count() const {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stopped_)
            return 0;
        return static_cast<size_t>(
            std::count_if(workers_.begin(), workers_.end(), [](const auto& worker) { return !worker->leased; }));
    }

  private:
    void require_running() const {
        if (stopped_)
            throw std::runtime_error("Detection worker pool is stopped");
    }

    Worker* reserve_idle_worker() {
        for (auto& worker : workers_) {
            if (!worker->leased) {
                worker->leased = true;
                return worker.get();
            }
        }
        return nullptr;
    }

    void release_worker(Worker* worker) {
        std::lock_guard<std::mutex> lock(mutex_);
        worker->leased = false;
    }

    static void worker_loop(Worker& worker) {
        for (;;) {
            std::shared_ptr<Job> job;
            {
                std::unique_lock<std::mutex> lock(worker.mutex);
                worker.cv.wait(lock, [&] { return worker.stopping || worker.pending != nullptr; });
                if (worker.stopping)
                    return;
                job = std::move(worker.pending);
            }
            const WorkerFault fault = contain_worker_operation([&] { job->operation(); });
            job->operation = {}; // Release captures before publishing completion or permitting reuse.
            {
                std::lock_guard<std::mutex> lock(job->mutex);
                job->fault = fault;
                job->complete = true;
            }
            job->cv.notify_one();
        }
    }

    mutable std::mutex mutex_;
    std::vector<std::unique_ptr<Worker>> workers_;
    bool stopped_ = false;
    bool shutting_down_ = false;
    bool shutdown_complete_ = false;
};

// One pool per plugin module across translation units; no cap/shrink. Idle capacity is the high-water number of
// simultaneous filter jobs/leases. Filter stop joins its job; module unload joins the actual reusable OS threads.
inline WorkerThreadPool& detection_worker_thread_pool() {
    // No static destructor may join/terminate at unload/exit; obs_module_unload performs explicit shutdown.
    static WorkerThreadPool* pool = new WorkerThreadPool();
    return *pool;
}

} // namespace autoframing
