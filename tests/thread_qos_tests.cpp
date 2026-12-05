#include "thread_qos.hpp"

#include <iostream>

#ifdef _WIN32
#include <thread>
#endif

using namespace autoframing;

int main() {
#ifdef _WIN32
    bool request_succeeded = false;
    bool ensure_succeeded = false;
    std::thread caller([&] {
        request_succeeded = request_high_thread_qos();
        const bool first = ensure_high_thread_qos_for_current_thread();
        const bool second = ensure_high_thread_qos_for_current_thread();
        ensure_succeeded = first && second;
    });
    caller.join();
    if (!request_succeeded || !ensure_succeeded) {
        std::cerr << "Expected high QoS requests to succeed on a new thread\n";
        return 1;
    }

    struct WorkerState {
        int calls = 0;
        bool finished = false;
    } state;
    auto* handle = start_high_qos_thread(
        [](void* parameter) {
            auto& worker_state = *static_cast<WorkerState*>(parameter);
            ++worker_state.calls;
            worker_state.finished = true;
        },
        &state);
    if (handle == nullptr) {
        std::cerr << "Expected a high QoS thread handle\n";
        return 1;
    }
    join_high_qos_thread(handle);
    if (state.calls != 1 || !state.finished) {
        std::cerr << "Expected join to wait for one worker call with the supplied parameter\n";
        return 1;
    }
#else
    if (request_high_thread_qos()) {
        std::cerr << "Expected high QoS to be unavailable on this platform\n";
        return 1;
    }
#endif

    if (!claim_thread_qos_failure_report() || claim_thread_qos_failure_report()) {
        std::cerr << "Expected exactly one failure report claim\n";
        return 1;
    }
    return 0;
}
