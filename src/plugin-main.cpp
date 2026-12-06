#include "build_metadata.hpp"
#include "callback_exception_containment.hpp"
#include "obs_websocket_status.hpp"
#include "onnx_runtime_environment.hpp"
#include "worker_thread_pool.hpp"

#include <obs-module.h>
#include <onnxruntime_cxx_api.h>
#include <util/platform.h>

#include <algorithm>

namespace autoframing {
void register_auto_framing_filter(bool directml_available);
}

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE(PLUGIN_NAME, "en-US")

MODULE_EXPORT const char* obs_module_description(void) {
    return "Automatic virtual crop and pan video filter for OBS Studio.";
}

namespace {

bool query_directml_availability() {
    try {
        const auto providers = Ort::GetAvailableProviders();
        return std::find(providers.begin(), providers.end(), "DmlExecutionProvider") != providers.end();
    } catch (...) {
        blog(LOG_WARNING,
             "[obs-auto-framing] Could not query ONNX Runtime providers; GPU processing remains selectable.");
        return true;
    }
}

} // namespace

bool obs_module_load_impl(void) {
    const std::string version = autoframing::plugin_log_version_display();
    blog(LOG_INFO, "[obs-auto-framing] loaded (version %s)", version.c_str());
    autoframing::register_auto_framing_filter(query_directml_availability());
    return true;
}

bool obs_module_load(void) {
    return autoframing::contain_callback_value<bool>(
        [] { return obs_module_load_impl(); }, false,
        [](autoframing::CallbackExceptionClass exception) noexcept {
            const char* failure =
                exception == autoframing::CallbackExceptionClass::BadAllocation
                    ? "allocation failure"
                    : (exception == autoframing::CallbackExceptionClass::StandardException ? "standard exception"
                                                                                           : "unknown exception");
            try {
                blog(LOG_ERROR,
                     "[obs-auto-framing] module load failed after %s; plugin registration was not "
                     "reported as successful.",
                     failure);
            } catch (...) {
            }
        });
}

void obs_module_unload_impl(void) {
    if (!autoframing::detection_worker_thread_pool().shutdown())
        throw std::runtime_error("Detection worker pool still has unjoined filter jobs");
    autoframing::release_onnx_runtime_environment();
    blog(LOG_INFO, "[obs-auto-framing] unloaded");
}

void obs_module_unload(void) {
    autoframing::stop_runtime_status_requests();
    autoframing::contain_callback_void(
        [] { obs_module_unload_impl(); },
        [](autoframing::CallbackExceptionClass exception) noexcept {
            const char* failure =
                exception == autoframing::CallbackExceptionClass::BadAllocation
                    ? "allocation failure"
                    : (exception == autoframing::CallbackExceptionClass::StandardException ? "standard exception"
                                                                                           : "unknown exception");
            try {
                blog(LOG_ERROR, "[obs-auto-framing] module unload contained a %s; unloading continues.", failure);
            } catch (...) {
            }
        });
}
