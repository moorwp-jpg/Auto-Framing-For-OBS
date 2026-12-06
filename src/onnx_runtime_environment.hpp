#pragma once

#include <memory>

namespace Ort {
struct Env;
}

namespace autoframing {

std::shared_ptr<Ort::Env> acquire_onnx_runtime_environment();
void release_onnx_runtime_environment() noexcept;

} // namespace autoframing
