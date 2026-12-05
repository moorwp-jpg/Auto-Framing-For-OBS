#include "onnx_pose_estimator.hpp"

#include "letterbox.hpp"
#include "onnx_run_cancellation.hpp"
#include "onnx_session_options.hpp"
#include "onnx_tensor_contract.hpp"
#include "windows_path.hpp"
#include "yolo_pose_postprocess.hpp"

#include <obs-module.h>
#include <onnxruntime_cxx_api.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <thread>
namespace autoframing {
namespace {
float pixel(const Frame& frame, int x, int y, int channel) {
    const size_t offset = static_cast<size_t>(y) * frame.rgba_stride + static_cast<size_t>(x) * 4 + channel;
    return frame.rgba[offset];
}
std::vector<float> prepare(const Frame& frame, int width, int height, LetterboxInfo& info,
                           const WorkerCancellationCoordinator* cancellation) {
    info.input_width = width;
    info.input_height = height;
    info.scale = std::min(float(width) / frame.width, float(height) / frame.height);
    info.resized_width = std::max(1, int(std::round(frame.width * info.scale)));
    info.resized_height = std::max(1, int(std::round(frame.height * info.scale)));
    info.pad_x = (width - info.resized_width) * .5f;
    info.pad_y = (height - info.resized_height) * .5f;
    const size_t plane = static_cast<size_t>(width) * height;
    std::vector<float> data(plane * 3, 114.0f / 255.0f);
    for (int y = 0; y < info.resized_height; ++y) {
        if (cancellation != nullptr && cancellation->stop_requested())
            return {};
        for (int x = 0; x < info.resized_width; ++x) {
            const int sx = std::clamp(int((x + .5f) / info.scale), 0, int(frame.width) - 1),
                      sy = std::clamp(int((y + .5f) / info.scale), 0, int(frame.height) - 1);
            const size_t index = static_cast<size_t>(int(info.pad_y) + y) * width + int(info.pad_x) + x;
            data[index] = pixel(frame, sx, sy, 0) / 255.0f;
            data[plane + index] = pixel(frame, sx, sy, 1) / 255.0f;
            data[plane * 2 + index] = pixel(frame, sx, sy, 2) / 255.0f;
        }
    }
    return data;
}
std::string shape(const std::vector<int64_t>& values) { return format_yolo_pose_output_shape(values); }
TensorValueKind tensor_value_kind(ONNXType type) {
    return type == ONNX_TYPE_TENSOR ? TensorValueKind::Tensor : TensorValueKind::Other;
}
TensorElementType tensor_element_type(ONNXTensorElementDataType type) {
    return type == ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT ? TensorElementType::Float32 : TensorElementType::Other;
}
TensorMetadata tensor_metadata(const Ort::TypeInfo& type) {
    TensorMetadata metadata;
    metadata.value_kind = tensor_value_kind(type.GetONNXType());
    if (metadata.value_kind == TensorValueKind::Tensor) {
        const auto tensor = type.GetTensorTypeAndShapeInfo();
        metadata.element_type = tensor_element_type(tensor.GetElementType());
        metadata.shape = tensor.GetShape();
    }
    return metadata;
}
} // namespace
struct OnnxPoseEstimator::Impl {
    OnnxPoseEstimatorConfig config;
    std::string error_message;
    std::string provider;
    std::unique_ptr<Ort::Env> env;
    std::unique_ptr<Ort::Session> session;
    std::string input_name;
    std::string output_name;
    TensorContractResult input_contract;
    TensorContractResult output_contract;
    int input_width = 640, input_height = 640;
    explicit Impl(OnnxPoseEstimatorConfig value)
        : config(std::move(value)), provider(onnx_execution_provider_label(config.execution_provider)) {
        try {
#ifdef _WIN32
            const WindowsPathConversion model_path = strict_utf8_to_windows_path(config.model_path);
            if (!model_path.valid()) {
                error_message = windows_path_conversion_error_message(model_path);
                blog(LOG_WARNING, "[obs-auto-framing] pose model unavailable; track-box framing remains active: %s",
                     error_message.c_str());
                return;
            }
#endif
            env = std::make_unique<Ort::Env>(ORT_LOGGING_LEVEL_WARNING, "obs-auto-framing-pose");
            const auto plan =
                plan_onnx_session(config.execution_provider, config.device_id, std::thread::hardware_concurrency());
            if (config.execution_provider == OnnxExecutionProvider::DirectMl)
                blog(LOG_INFO, "[obs-auto-framing] pose ONNX Runtime DirectML device_id=%d", config.device_id);
            auto options = make_onnx_session_options(plan);
#ifdef _WIN32
            session = std::make_unique<Ort::Session>(*env, model_path.path.c_str(), options);
#else
            session = std::make_unique<Ort::Session>(*env, config.model_path.c_str(), options);
#endif
            blog(LOG_INFO, "[obs-auto-framing] %s", onnx_session_threading_message("pose", plan).c_str());
            Ort::AllocatorWithDefaultOptions allocator;
            const size_t input_count = session->GetInputCount();
            const size_t output_count = session->GetOutputCount();
            TensorContractResult io_contract = validate_model_io_contract(input_count, true, output_count, true);
            if (!io_contract.accepted) {
                error_message = tensor_contract_error_message(io_contract);
                session.reset();
                blog(LOG_WARNING,
                     "[obs-auto-framing] pose model contract rejected; track-box framing remains active: %s",
                     error_message.c_str());
                return;
            }
            auto allocated_input_name = session->GetInputNameAllocated(0, allocator);
            auto allocated_output_name = session->GetOutputNameAllocated(0, allocator);
            io_contract = validate_model_io_contract(input_count, valid_tensor_name(allocated_input_name.get()),
                                                     output_count, valid_tensor_name(allocated_output_name.get()));
            if (!io_contract.accepted) {
                error_message = tensor_contract_error_message(io_contract);
                session.reset();
                blog(LOG_WARNING,
                     "[obs-auto-framing] pose model contract rejected; track-box framing remains active: %s",
                     error_message.c_str());
                return;
            }
            input_name = allocated_input_name.get();
            output_name = allocated_output_name.get();
            input_contract = validate_input_tensor_contract(tensor_metadata(session->GetInputTypeInfo(0)), 640, 640);
            if (!input_contract.accepted) {
                error_message = tensor_contract_error_message(input_contract);
                session.reset();
                blog(LOG_WARNING,
                     "[obs-auto-framing] pose model contract rejected; track-box framing remains active: %s",
                     error_message.c_str());
                return;
            }
            output_contract = validate_output_tensor_contract(OnnxModelContractKind::YoloPose,
                                                              tensor_metadata(session->GetOutputTypeInfo(0)));
            if (!output_contract.accepted) {
                error_message = tensor_contract_error_message(output_contract);
                session.reset();
                blog(LOG_WARNING,
                     "[obs-auto-framing] pose model contract rejected; track-box framing remains active: %s",
                     error_message.c_str());
                return;
            }
            input_height = input_contract.input_height;
            input_width = input_contract.input_width;
            blog(LOG_INFO, "[obs-auto-framing] pose ONNX output name=%s shape=%s", output_name.c_str(),
                 shape(output_contract.resolved_shape).c_str());
            blog(LOG_INFO, "[obs-auto-framing] pose ONNX loaded path=%s provider=%s input=%s",
                 config.model_path.c_str(), provider.c_str(), shape(input_contract.resolved_shape).c_str());
        } catch (const std::exception& e) {
            error_message =
                session != nullptr
                    ? "ONNX pose model contract inspection failed (metadata_access): required tensor metadata "
                      "could not be read safely."
                    : e.what();
            session.reset();
            blog(LOG_WARNING, "[obs-auto-framing] pose model unavailable; track-box framing remains active: %s",
                 error_message.c_str());
        }
    }
};
OnnxPoseEstimator::OnnxPoseEstimator(OnnxPoseEstimatorConfig config)
    : impl_(std::make_unique<Impl>(std::move(config))) {}
OnnxPoseEstimator::~OnnxPoseEstimator() = default;
bool OnnxPoseEstimator::ready() const {
    return impl_ && impl_->session != nullptr && !impl_->input_name.empty() && !impl_->output_name.empty() &&
           impl_->input_contract.accepted && impl_->output_contract.accepted;
}
const std::string& OnnxPoseEstimator::error() const {
    static const std::string empty;
    return impl_ ? impl_->error_message : empty;
}
const std::string& OnnxPoseEstimator::backend() const {
    static const std::string empty;
    return impl_ ? impl_->provider : empty;
}
PoseResult OnnxPoseEstimator::infer(const Frame& frame, const Rect& roi, const Size& source_size, uint64_t timestamp_ns,
                                    WorkerCancellationCoordinator* cancellation) {
#ifdef _WIN32
    if (!ensure_high_thread_qos_for_current_thread() && claim_thread_qos_failure_report())
        blog(LOG_WARNING, "[obs-auto-framing] thread QoS request failed; inference threads keep the Windows default");
#endif
    PoseResult result;
    if (cancellation != nullptr && cancellation->stop_requested())
        return result;
    if (!ready()) {
        result.error = error();
        return result;
    }
    if (!frame.has_rgba() || !roi.valid() || !source_size.valid()) {
        result.error = "Pose inference received invalid ROI frame.";
        return result;
    }
    try {
        LetterboxInfo info;
        auto data = prepare(frame, impl_->input_width, impl_->input_height, info, cancellation);
        if (cancellation != nullptr && cancellation->stop_requested())
            return result;
        const std::vector<int64_t>& dims = impl_->input_contract.resolved_shape;
        const TensorContractResult prepared_input =
            validate_prepared_input_buffer(impl_->input_contract, dims, data.size());
        if (!prepared_input.accepted) {
            impl_->error_message = tensor_contract_error_message(prepared_input);
            result.error = impl_->error_message;
            return result;
        }
        auto memory = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
        auto input = Ort::Value::CreateTensor<float>(memory, data.data(), data.size(), dims.data(), dims.size());
        std::array<const char*, 1> input_names{impl_->input_name.c_str()};
        std::array<const char*, 1> outputs{impl_->output_name.c_str()};
        OnnxRunCancellationScope run(cancellation);
        if (!run.can_run())
            return result;
        auto values =
            impl_->session->Run(run.run_options(), input_names.data(), &input, 1, outputs.data(), outputs.size());
        if (run.cancellation_requested())
            return result;
        if (values.size() != 1) {
            const TensorContractResult output_count =
                validate_model_io_contract(1, true, values.size(), values.size() == 1);
            result.error = tensor_contract_error_message(output_count);
            impl_->error_message = result.error;
            return result;
        }
        if (!values.front().IsTensor()) {
            TensorMetadata metadata;
            metadata.value_kind = TensorValueKind::Other;
            const TensorContractResult actual =
                validate_output_tensor_contract(OnnxModelContractKind::YoloPose, metadata);
            result.error = tensor_contract_error_message(actual);
            impl_->error_message = result.error;
            return result;
        }
        auto details = values.front().GetTensorTypeAndShapeInfo();
        const std::vector<int64_t> actual_shape = details.GetShape();
        const size_t actual_element_count = details.GetElementCount();
        const TensorContractResult actual_output = validate_output_tensor_contract(
            OnnxModelContractKind::YoloPose,
            {TensorValueKind::Tensor, tensor_element_type(details.GetElementType()), actual_shape},
            actual_element_count, &impl_->output_contract.resolved_shape);
        if (!actual_output.accepted) {
            result.error = tensor_contract_error_message(actual_output);
            impl_->error_message = result.error;
            return result;
        }
        auto parsed = postprocess_yolo_pose(
            values.front().GetTensorData<float>(), actual_element_count, actual_shape, info, roi, source_size,
            timestamp_ns, {impl_->config.score_floor, impl_->config.keypoint_threshold}, cancellation);
        if (cancellation != nullptr && cancellation->stop_requested())
            return result;
        impl_->error_message = parsed.result.error;
        return parsed.result;
    } catch (const std::exception& e) {
        if (cancellation != nullptr && cancellation->stop_requested())
            return result;
        impl_->error_message = e.what();
        result.error = error();
        return result;
    }
}
} // namespace autoframing
