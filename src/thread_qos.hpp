#pragma once

namespace autoframing {

bool request_high_thread_qos() noexcept;
bool ensure_high_thread_qos_for_current_thread() noexcept;
bool claim_thread_qos_failure_report() noexcept;

#ifdef _WIN32
void* start_high_qos_thread(void (*worker)(void*), void* parameter) noexcept;
void join_high_qos_thread(void* handle) noexcept;
#endif

} // namespace autoframing
