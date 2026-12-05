#include "obs_websocket_status.hpp"

#include "callback_exception_containment.hpp"

#include <obs-module.h>
#include <util/platform.h>

#include <atomic>
#include <exception>
#include <memory>

namespace autoframing {
namespace {

constexpr char vendor_name[] = "obs-auto-framing";
constexpr char request_type[] = "get_runtime_status";
std::atomic<bool> shutting_down{false};

using SourceRef = std::unique_ptr<obs_source_t, decltype(&obs_source_release)>;
using DataRef = std::unique_ptr<obs_data_t, decltype(&obs_data_release)>;
using ArrayRef = std::unique_ptr<obs_data_array_t, decltype(&obs_data_array_release)>;

bool is_auto_framing_filter(obs_source_t* source) {
    const char* id = obs_source_get_unversioned_id(source);
    return id && std::string_view(id) == auto_framing_filter_id;
}

struct FilterEnumeration {
    std::vector<RuntimeStatusFilterEntry> entries;
    std::exception_ptr error;
};

void collect_filter(obs_source_t*, obs_source_t* filter, void* context) noexcept {
    auto& result = *static_cast<FilterEnumeration*>(context);
    if (result.error)
        return;
    try {
        if (const char* name = obs_source_get_name(filter))
            result.entries.push_back({name, is_auto_framing_filter(filter)});
    } catch (...) {
        result.error = std::current_exception();
    }
}

void set_age(obs_data_t* response, const char* field, const std::optional<double>& age) {
    if (age)
        obs_data_set_double(response, field, *age);
}

void set_error(obs_data_t* response, RuntimeStatusError error, const std::vector<std::string>& names = {}) {
    const auto fields = runtime_status_error_fields(error, names);
    obs_data_set_bool(response, "ok", false);
    obs_data_set_int(response, "schema_version", runtime_status_schema_version);
    obs_data_set_string(response, "error", fields.error.data());
    obs_data_set_string(response, "message", fields.message.data());
    if (error == RuntimeStatusError::AmbiguousFilter) {
        ArrayRef filters(obs_data_array_create(), obs_data_array_release);
        for (const auto name : fields.filters) {
            DataRef item(obs_data_create(), obs_data_release);
            obs_data_set_string(item.get(), "name", name.data());
            obs_data_array_push_back(filters.get(), item.get());
        }
        obs_data_set_array(response, "filters", filters.get());
    }
}

void set_status(obs_data_t* response, const RuntimeStatusFields& fields) {
    obs_data_set_int(response, "schema_version", runtime_status_schema_version);
    obs_data_set_string(response, "plugin_version", fields.plugin_version.data());
    obs_data_set_int(response, "timestamp_ns", static_cast<long long>(fields.timestamp_ns));
    obs_data_set_string(response, "source_name", fields.source_name.data());
    obs_data_set_string(response, "filter_name", fields.filter_name.data());
    obs_data_set_bool(response, "filter_enabled", fields.filter_enabled);
    obs_data_set_bool(response, "auto_framing_enabled", fields.auto_framing_enabled);
    obs_data_set_string(response, "operator_state", fields.operator_state.data());
    obs_data_set_string(response, "status", fields.status.data());
    obs_data_set_string(response, "status_text", fields.status_text.data());

    DataRef processing(obs_data_create(), obs_data_release);
    obs_data_set_string(processing.get(), "choice", fields.processing.choice.data());
    obs_data_set_string(processing.get(), "provider", fields.processing.provider.data());
    obs_data_set_string(processing.get(), "fallback", fields.processing.fallback.data());
    obs_data_set_string(processing.get(), "gpu_name", fields.processing.gpu_name.data());
    obs_data_set_obj(response, "processing", processing.get());

    DataRef detection(obs_data_create(), obs_data_release);
    obs_data_set_bool(detection.get(), "detected", fields.detection.detected);
    obs_data_set_int(detection.get(), "candidate_count", static_cast<long long>(fields.detection.candidate_count));
    set_age(detection.get(), "age_ms", fields.detection.age_ms);
    set_age(detection.get(), "high_confidence_age_ms", fields.detection.high_confidence_age_ms);
    obs_data_set_double(detection.get(), "inference_ms", fields.detection.inference_ms);
    obs_data_set_int(detection.get(), "interval_ms", fields.detection.interval_ms);
    obs_data_set_int(detection.get(), "results_total", static_cast<long long>(fields.detection.results_total));
    obs_data_set_int(detection.get(), "confirmed_results_total",
                     static_cast<long long>(fields.detection.confirmed_results_total));
    obs_data_set_obj(response, "detection", detection.get());

    DataRef tracking(obs_data_create(), obs_data_release);
    obs_data_set_int(tracking.get(), "active_tracks", static_cast<long long>(fields.tracking.active_tracks));
    obs_data_set_int(tracking.get(), "lost_tracks", static_cast<long long>(fields.tracking.lost_tracks));
    obs_data_set_string(tracking.get(), "tracker_state", fields.tracking.tracker_state.data());
    obs_data_set_string(tracking.get(), "reacquisition_state", fields.tracking.reacquisition_state.data());
    obs_data_set_string(tracking.get(), "subject_lock", fields.tracking.subject_lock.data());
    obs_data_set_bool(tracking.get(), "subject_locked", fields.tracking.subject_locked);
    obs_data_set_obj(response, "tracking", tracking.get());

    DataRef crop(obs_data_create(), obs_data_release);
    obs_data_set_double(crop.get(), "x", fields.crop.x);
    obs_data_set_double(crop.get(), "y", fields.crop.y);
    obs_data_set_double(crop.get(), "width", fields.crop.width);
    obs_data_set_double(crop.get(), "height", fields.crop.height);
    obs_data_set_obj(response, "crop", crop.get());

    DataRef source(obs_data_create(), obs_data_release);
    obs_data_set_int(source.get(), "width", fields.source.width);
    obs_data_set_int(source.get(), "height", fields.source.height);
    obs_data_set_obj(response, "source", source.get());
    obs_data_set_bool(response, "ok", true);
}

struct StatusLookup {
    RuntimeStatusError error = RuntimeStatusError::FilterNotReady;
    std::vector<std::string> names;
    RuntimeStatusSnapshot snapshot;
};

StatusLookup lookup_status(obs_data_t* request) {
    if (shutting_down.load(std::memory_order_acquire))
        return {RuntimeStatusError::ShuttingDown, {}, {}};
    const std::string_view source_name = request ? obs_data_get_string(request, "source_name") : "";
    std::optional<std::string_view> filter_name;
    if (request && obs_data_has_user_value(request, "filter_name"))
        filter_name = obs_data_get_string(request, "filter_name");
    const auto validation = validate_runtime_status_parameters(source_name, filter_name);
    if (validation != RuntimeStatusError::None)
        return {validation, {}, {}};

    const SourceRef source(obs_get_source_by_name(source_name.data()), obs_source_release);
    if (!source)
        return {RuntimeStatusError::SourceNotFound, {}, {}};

    FilterEnumeration filters;
    obs_source_enum_filters(source.get(), collect_filter, &filters);
    if (filters.error)
        std::rethrow_exception(filters.error);
    auto selection = select_runtime_status_filter(filters.entries, filter_name);
    if (selection.error != RuntimeStatusError::None)
        return {selection.error, std::move(selection.names), {}};

    const SourceRef filter(obs_source_get_filter_by_name(source.get(), selection.names.front().c_str()),
                           obs_source_release);
    if (!filter)
        return {RuntimeStatusError::FilterNotFound, {}, {}};
    if (!is_auto_framing_filter(filter.get()))
        return {RuntimeStatusError::NotAutoFramingFilter, {}, {}};
    void* data = obs_obj_get_data(filter.get());
    if (!data)
        return {};

    auto snapshot = copy_runtime_status(data);
    snapshot.source_name = source_name;
    snapshot.filter_name = std::move(selection.names.front());
    snapshot.filter_enabled = obs_source_enabled(filter.get());
    if (!snapshot.filter_enabled || snapshot.status == RuntimeStatus::Fault)
        snapshot.crop =
            framing_full_crop({static_cast<float>(snapshot.source_width), static_cast<float>(snapshot.source_height)});
    return {RuntimeStatusError::None, {}, std::move(snapshot)};
}

void handle_request(obs_data_t* request, obs_data_t* response, void*) noexcept {
    contain_callback_void(
        [&] {
            const auto result = lookup_status(request);
            if (result.error == RuntimeStatusError::None)
                set_status(response, runtime_status_fields(result.snapshot));
            else
                set_error(response, result.error, result.names);
        },
        [&](CallbackExceptionClass) noexcept {
            try {
                set_error(response, RuntimeStatusError::FilterNotReady);
            } catch (...) {
            }
        });
}

struct VendorRequestCallback {
    void (*request)(obs_data_t*, obs_data_t*, void*);
    void* context;
};

VendorRequestCallback status_callback{handle_request, nullptr};

struct CallData {
    calldata_t data{};
    ~CallData() { calldata_free(&data); }
};

constexpr char unavailable[] = "[obs-auto-framing] obs-websocket not available; runtime status request not registered.";

void register_runtime_status_request() {
    CallData handshake;
    if (!proc_handler_call(obs_get_proc_handler(), "obs_websocket_api_get_ph", &handshake.data)) {
        blog(LOG_INFO, "%s", unavailable);
        return;
    }
    auto* api = static_cast<proc_handler_t*>(calldata_ptr(&handshake.data, "ph"));
    CallData version;
    CallData registration;
    calldata_set_string(&registration.data, "name", vendor_name);
    if (!api || !proc_handler_call(api, "get_api_version", &version.data) ||
        !proc_handler_call(api, "vendor_register", &registration.data)) {
        blog(LOG_WARNING, "%s", unavailable);
        return;
    }
    void* vendor = calldata_ptr(&registration.data, "vendor");
    CallData request;
    calldata_set_ptr(&request.data, "vendor", vendor);
    calldata_set_string(&request.data, "type", request_type);
    calldata_set_ptr(&request.data, "callback", &status_callback);
    if (!vendor || !proc_handler_call(api, "vendor_request_register", &request.data) ||
        !calldata_bool(&request.data, "success")) {
        blog(LOG_WARNING, "%s", unavailable);
        return;
    }
    blog(LOG_INFO, "[obs-auto-framing] obs-websocket runtime status request registered (API version %lld).",
         calldata_int(&version.data, "version"));
}

} // namespace

void stop_runtime_status_requests() noexcept { shutting_down.store(true, std::memory_order_release); }

} // namespace autoframing

void obs_module_post_load(void) {
    autoframing::contain_callback_void([] { autoframing::register_runtime_status_request(); },
                                       [](autoframing::CallbackExceptionClass) noexcept {
                                           try {
                                               blog(LOG_WARNING, "%s", autoframing::unavailable);
                                           } catch (...) {
                                           }
                                       });
}
