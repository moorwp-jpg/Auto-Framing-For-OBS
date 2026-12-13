#include "process_wide_resource.hpp"

#include <array>
#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <thread>

#undef assert
#define assert(condition) ((condition) ? static_cast<void>(0) : std::abort())

using autoframing::ProcessWideResource;
using namespace std::chrono_literals;

namespace {

struct Counts {
    std::atomic<int> constructions{0};
    std::atomic<int> destructions{0};
};

struct Resource {
    explicit Resource(Counts& counts) : counts(counts) { ++counts.constructions; }

    ~Resource() { ++counts.destructions; }

    Counts& counts;
};

template <typename Action> void expect_runtime_error(Action action) {
    try {
        action();
    } catch (const std::runtime_error&) {
        return;
    }
    std::abort();
}

void concurrent_acquisition_and_retention() {
    Counts counts;
    ProcessWideResource<Resource> holder;
    constexpr std::size_t thread_count = 8;
    std::array<std::thread, thread_count> threads;
    std::array<std::shared_ptr<Resource>, thread_count> resources;
    std::atomic<int> factory_calls{0};
    std::mutex mutex;
    std::condition_variable ready;
    std::condition_variable start;
    std::size_t waiting = 0;
    bool started = false;

    const auto factory = [&] {
        ++factory_calls;
        std::this_thread::sleep_for(20ms);
        return std::make_unique<Resource>(counts);
    };

    for (std::size_t index = 0; index < threads.size(); ++index) {
        threads[index] = std::thread([&, index] {
            {
                std::unique_lock<std::mutex> lock(mutex);
                ++waiting;
                ready.notify_one();
                start.wait(lock, [&] { return started; });
            }
            resources[index] = holder.acquire(factory);
        });
    }

    {
        std::unique_lock<std::mutex> lock(mutex);
        ready.wait(lock, [&] { return waiting == threads.size(); });
        started = true;
    }
    start.notify_all();
    for (auto& thread : threads)
        thread.join();

    assert(factory_calls == 1 && counts.constructions == 1);
    const auto* first = resources.front().get();
    assert(first);
    for (auto& resource : resources) {
        assert(resource.get() == first);
        resource.reset();
    }

    assert(counts.destructions == 0);
    assert(holder.acquire(factory).get() == first);
    assert(factory_calls == 1);
}

void release_with_outstanding_reference() {
    Counts counts;
    ProcessWideResource<Resource> holder;
    auto resource = holder.acquire([&] { return std::make_unique<Resource>(counts); });

    assert(holder.release());
    assert(holder.released());
    assert(counts.destructions == 0);
    resource.reset();
    assert(counts.destructions == 1);
    assert(!holder.release());
    assert(counts.destructions == 1);
}

void release_without_outstanding_references() {
    Counts counts;
    ProcessWideResource<Resource> holder;
    holder.acquire([&] { return std::make_unique<Resource>(counts); });
    assert(counts.destructions == 0);
    assert(holder.release());
    assert(counts.destructions == 1);
}

void released_holders_refuse_acquisition() {
    Counts counts;
    ProcessWideResource<Resource> holder;
    ProcessWideResource<Resource> unused;
    int factory_calls = 0;
    const auto factory = [&] {
        ++factory_calls;
        return std::make_unique<Resource>(counts);
    };

    holder.acquire(factory);
    assert(holder.release());
    assert(!holder.release());
    expect_runtime_error([&] { holder.acquire(factory); });

    assert(!unused.released());
    assert(!unused.release());
    assert(unused.released());
    expect_runtime_error([&] { unused.acquire(factory); });
    assert(factory_calls == 1);
}

void failed_creation_can_be_retried() {
    Counts counts;
    ProcessWideResource<Resource> holder;
    int factory_calls = 0;
    const auto factory = [&]() -> std::shared_ptr<Resource> {
        ++factory_calls;
        if (factory_calls == 1)
            throw std::runtime_error("creation failed");
        if (factory_calls == 2)
            return nullptr;
        return std::make_shared<Resource>(counts);
    };
    expect_runtime_error([&] { holder.acquire(factory); });
    expect_runtime_error([&] { holder.acquire(factory); });
    assert(counts.constructions == 0);
    assert(holder.acquire(factory));
    assert(factory_calls == 3 && counts.constructions == 1);
}

struct ReleaseWitness {
    ProcessWideResource<ReleaseWitness>& holder;
    int& destructions;

    ReleaseWitness(ProcessWideResource<ReleaseWitness>& holder, int& destructions)
        : holder(holder), destructions(destructions) {}

    ~ReleaseWitness() {
        assert(holder.released());
        ++destructions;
    }
};

void destruction_can_reenter_holder() {
    int destructions = 0;
    ProcessWideResource<ReleaseWitness> holder;
    holder.acquire([&] { return std::make_unique<ReleaseWitness>(holder, destructions); });
    assert(holder.release());
    assert(destructions == 1);
}

} // namespace

int main() {
    concurrent_acquisition_and_retention();
    release_with_outstanding_reference();
    release_without_outstanding_references();
    released_holders_refuse_acquisition();
    failed_creation_can_be_retried();
    destruction_can_reenter_holder();
}
