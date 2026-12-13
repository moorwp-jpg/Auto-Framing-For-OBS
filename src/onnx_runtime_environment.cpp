#include "onnx_runtime_environment.hpp"

#include "process_wide_resource.hpp"

#include <obs-module.h>
#include <onnxruntime_cxx_api.h>

#include <stdexcept>

namespace autoframing {
namespace {

ProcessWideResource<Ort::Env>* environment_holder(bool create) {
    // If unload comes first, initialize the pointer to null permanently.
    static auto* const holder = create ? new ProcessWideResource<Ort::Env> : nullptr;
    return holder;
}

} // namespace

std::shared_ptr<Ort::Env> acquire_onnx_runtime_environment() {
    auto* holder = environment_holder(true);
    if (!holder)
        throw std::runtime_error("ONNX Runtime environment has been released");

    bool created = false;
    auto environment = holder->acquire([&created] {
        auto resource = std::make_shared<Ort::Env>(ORT_LOGGING_LEVEL_WARNING, "obs-auto-framing");
        created = true;
        return resource;
    });
    if (created)
        blog(LOG_INFO, "[obs-auto-framing] ONNX Runtime environment created");
    return environment;
}

void release_onnx_runtime_environment() noexcept {
    auto* holder = environment_holder(false);
    if (holder && holder->release())
        blog(LOG_INFO, "[obs-auto-framing] ONNX Runtime environment released");
}

} // namespace autoframing
