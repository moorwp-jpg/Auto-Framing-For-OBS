#pragma once

#include "runtime_status.hpp"

namespace autoframing {

inline constexpr char auto_framing_filter_id[] = "obs_auto_framing_filter";

RuntimeStatusSnapshot copy_runtime_status(void* filter_data);
void stop_runtime_status_requests() noexcept;

} // namespace autoframing
