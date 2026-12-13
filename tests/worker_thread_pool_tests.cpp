#include "worker_thread_pool.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <future>
#include <iostream>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <type_traits>

using namespace autoframing;
using namespace std::chrono_literals;

namespace {

void require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << "worker_thread_pool_tests: " << message << '\n';
        std::abort();
    }
}

class Gate {
  public:
    void enter() {
        std::unique_lock<std::mutex> lock(mutex_);
        ++entered_;
        cv_.notify_all();
        cv_.wait(lock, [&] { return released_; });
    }
    void wait_for(int count) {
        std::unique_lock<std::mutex> lock(mutex_);
        require(cv_.wait_for(lock, 2s, [&] { return entered_ >= count; }), "jobs reached latch");
    }
    void release() {
        std::lock_guard<std::mutex> lock(mutex_);
        released_ = true;
        cv_.notify_all();
    }

  private:
    std::mutex mutex_;
    std::condition_variable cv_;
    int entered_ = 0;
    bool released_ = false;
};

// Test-only TLS witnesses actual OS-thread exit; the application pool itself owns no thread_local state.
struct ExitWitness {
    std::atomic<int>* exits = nullptr;
    ~ExitWitness() {
        if (exits != nullptr)
            ++*exits;
    }
};
void witness_exit(std::atomic<int>& exits) {
    thread_local ExitWitness witness;
    witness.exits = &exits;
}

void sequential_jobs_reuse_one_live_thread() {
    std::atomic<int> exits{0};
    WorkerThreadPool pool;
    std::thread::id first, second;
    auto one = pool.start([&] {
        witness_exit(exits);
        first = std::this_thread::get_id();
        require(pool.idle_count() == 0, "pool mutex is not held during the job");
    });
    require(one.joinable(), "new handle is joinable");
    require(one.join() == WorkerFault::None, "first job completes normally");
    require(!one.joinable() && pool.idle_count() == 1 && exits == 0, "join parks rather than exits the thread");
    auto two = pool.start([&] { second = std::this_thread::get_id(); });
    require(two.join() == WorkerFault::None, "second job completes normally");
    require(first == second && exits == 0, "sequential jobs use the same still-live OS thread");
    require(pool.shutdown() && exits == 1 && pool.idle_count() == 0, "shutdown joins the parked OS thread");
    require(pool.shutdown(), "completed shutdown is idempotent");
    std::cout << "PASS sequential reuse and idle shutdown\n";
}

void simultaneous_jobs_have_distinct_threads() {
    WorkerThreadPool pool;
    Gate gate;
    std::thread::id first, second;
    auto one = pool.start([&] {
        first = std::this_thread::get_id();
        gate.enter();
    });
    auto two = pool.start([&] {
        second = std::this_thread::get_id();
        gate.enter();
    });
    gate.wait_for(2);
    require(first != second && pool.idle_count() == 0, "simultaneous jobs have separate leased threads");
    gate.release();
    one.join();
    two.join();
    require(pool.idle_count() == 2, "both completed, joined jobs return their threads to idle");
    require(pool.shutdown(), "two idle threads shut down");
    std::cout << "PASS simultaneous jobs and idle count\n";
}

struct Capture {
    explicit Capture(std::atomic<bool>& destroyed) : destroyed(destroyed) {}
    ~Capture() { destroyed = true; }
    std::atomic<bool>& destroyed;
};

void join_waits_for_return_and_capture_cleanup() {
    WorkerThreadPool pool;
    Gate gate;
    std::atomic<bool> finished{false};
    std::atomic<bool> destroyed{false};
    std::atomic<bool> joined{false};
    auto capture = std::make_shared<Capture>(destroyed);
    auto job = pool.start([&, capture] {
        gate.enter();
        finished = true;
    });
    capture.reset();
    gate.wait_for(1);
    std::promise<void> join_started;
    std::thread joiner([&] {
        join_started.set_value();
        require(job.join() == WorkerFault::None, "join succeeds");
        require(finished && destroyed, "join observes returned body and destroyed callable captures");
        joined = true;
    });
    require(join_started.get_future().wait_for(2s) == std::future_status::ready, "joiner starts");
    require(!finished && !joined && !destroyed, "blocked job has not completed");
    gate.release();
    joiner.join();
    require(joined && !job.joinable(), "join completed only after job return");
    require(pool.shutdown(), "wait test shuts down");
    std::cout << "PASS join waits for body and capture release\n";
}

void busy_shutdown_never_waits_on_its_job() {
    WorkerThreadPool pool;
    Gate gate;
    std::atomic<bool> self_rejected{false};
    auto job = pool.start([&] {
        self_rejected = !pool.shutdown();
        gate.enter();
    });
    gate.wait_for(1);
    require(self_rejected && !pool.shutdown(), "self/external shutdown rejects outstanding leases without waiting");
    // Busy is an unsuccessful shutdown, not cancellation or a partially stopped pool.
    auto other = pool.start([] {});
    other.join();
    gate.release();
    job.join();
    require(pool.shutdown(), "shutdown succeeds after every handle is joined");
    const auto fault = contain_worker_operation([&] {
        auto rejected = pool.start([] {});
        rejected.join();
    });
    require(thread_start_fault(fault) == WorkerFault::ThreadStartFailure,
            "start after shutdown uses existing containment");
    std::cout << "PASS busy shutdown and stopped admission\n";
}

void throwing_jobs_are_contained_and_thread_reusable() {
    WorkerThreadPool pool;
    std::thread::id before, after;
    auto standard = pool.start([&] {
        before = std::this_thread::get_id();
        throw std::runtime_error("expected");
    });
    require(standard.join() == WorkerFault::StandardException, "standard job exception is contained");
    auto unknown = pool.start([] { throw 7; });
    require(unknown.join() == WorkerFault::UnknownException, "unknown job exception is contained");
    auto healthy = pool.start([&] { after = std::this_thread::get_id(); });
    require(healthy.join() == WorkerFault::None && before == after, "fault does not retire or poison the thread");
    require(pool.shutdown(), "fault test shuts down");
    std::cout << "PASS job exception containment and reuse\n";
}

void handle_move_and_completed_lease() {
    static_assert(!std::is_copy_constructible_v<WorkerThreadPool::Handle>, "job handle must be move-only");
    static_assert(std::is_nothrow_move_constructible_v<WorkerThreadPool::Handle>, "handle move cannot throw");
    WorkerThreadPool pool;
    std::promise<void> returned;
    auto one = pool.start([&] { returned.set_value(); });
    require(returned.get_future().wait_for(2s) == std::future_status::ready, "job reached return");
    WorkerThreadPool::Handle two(std::move(one));
    WorkerThreadPool::Handle three;
    three = std::move(two);
    require(!one.joinable() && !two.joinable() && three.joinable(), "moves preserve exactly one lease");
    require(!pool.shutdown(), "completed but unjoined lease also rejects shutdown");
    three.join();
    require(pool.shutdown(), "moved lease releases normally");
    std::cout << "PASS move-only handles and completed lease\n";
}

} // namespace

int main() {
    sequential_jobs_reuse_one_live_thread();
    simultaneous_jobs_have_distinct_threads();
    join_waits_for_return_and_capture_cleanup();
    busy_shutdown_never_waits_on_its_job();
    throwing_jobs_are_contained_and_thread_reusable();
    handle_move_and_completed_lease();
    std::cout << "worker_thread_pool_tests passed\n";
    return 0;
}
