#include "onnx_person_detector.hpp"

#include "detector_preprocess.hpp"
#include "directml_fallback.hpp"
#include "geometry.hpp"
#include "letterbox.hpp"
#include "onnx_run_cancellation.hpp"
#include "onnx_runtime_environment.hpp"
#include "onnx_session_options.hpp"
#include "onnx_tensor_contract.hpp"
#include "windows_path.hpp"
#include "yolo_postprocess.hpp"
#include "yolox_postprocess.hpp"

#include <obs-module.h>
#include <onnxruntime_cxx_api.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <numeric>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>

namespace autoframing {
namespace {

constexpr int default_input_size = 416;
constexpr int default_yolo_input_size = 640;

std::string format_shape(const std::vector<int64_t>& shape) {
    std::string formatted = "[";
    for (size_t i = 0; i < shape.size(); ++i) {
        if (i > 0) {
            formatted += ", ";
        }
        formatted += std::to_string(shape[i]);
    }
    formatted += "]";
    return formatted;
}

OnnxModelContractKind detector_contract_kind(ModelFamily family) {
    return family == ModelFamily::YoloExperimental ? OnnxModelContractKind::YoloEndToEndPerson
                                                   : OnnxModelContractKind::YoloXPerson;
}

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

std::string format_actual_output_shapes(const std::vector<Ort::Value>& outputs) {
    std::string formatted;
    for (size_t i = 0; i < outputs.size(); ++i) {
        if (i > 0) {
            formatted += "; ";
        }
        formatted += "[";
        formatted += std::to_string(i);
        formatted += "]=";
        if (!outputs[i].IsTensor()) {
            formatted += "(non-tensor)";
            continue;
        }
        formatted += format_shape(outputs[i].GetTensorTypeAndShapeInfo().GetShape());
    }
    return formatted;
}

} // namespace

struct OnnxPersonDetector::Impl {
    OnnxPersonDetectorConfig config;
    std::string error_message;
    std::shared_ptr<Ort::Env> env;
    std::unique_ptr<Ort::Session> session;
    std::string input_name;
    std::string output_name;
    std::vector<float> input_tensor;
    std::vector<int64_t> input_shape;
    std::vector<int64_t> output_shape;
    TensorContractResult input_contract;
    TensorContractResult output_contract;
    std::string logged_actual_output_signature;
    int input_width = default_input_size;
    int input_height = default_input_size;
    FailureLogLimiter inference_failure_logs;

    explicit Impl(OnnxPersonDetectorConfig detector_config) : config(std::move(detector_config)) {
        try {
#ifdef _WIN32
            const WindowsPathConversion model_path = strict_utf8_to_windows_path(config.model_path);
            if (!model_path.valid()) {
                error_message = windows_path_conversion_error_message(model_path);
                blog(LOG_ERROR, "[obs-auto-framing] ONNX detector initialization failed: %s", error_message.c_str());
                return;
            }
#endif
            env = acquire_onnx_runtime_environment();

            if (config.execution_provider == OnnxExecutionProvider::DirectMl) {
                blog(LOG_INFO,
                     "[obs-auto-framing] attempting ONNX Runtime DirectML execution provider initialization "
                     "(device_id=%d)",
                     config.device_id);
            }

            const auto plan =
                plan_onnx_session(config.execution_provider, config.device_id, std::thread::hardware_concurrency());
            auto options = make_onnx_session_options(plan);

#ifdef _WIN32
            session = std::make_unique<Ort::Session>(*env, model_path.path.c_str(), options);
#else
            session = std::make_unique<Ort::Session>(*env, config.model_path.c_str(), options);
#endif
            blog(LOG_INFO, "[obs-auto-framing] %s", onnx_session_threading_message("detector", plan).c_str());

            Ort::AllocatorWithDefaultOptions allocator;
            const size_t input_count = session->GetInputCount();
            const size_t output_count = session->GetOutputCount();
            TensorContractResult io_contract = validate_model_io_contract(input_count, true, output_count, true);
            if (!io_contract.accepted) {
                error_message = tensor_contract_error_message(io_contract);
                blog(LOG_ERROR, "[obs-auto-framing] ONNX detector model contract rejected: %s", error_message.c_str());
                session.reset();
                return;
            }

            auto allocated_input_name = session->GetInputNameAllocated(0, allocator);
            auto allocated_output_name = session->GetOutputNameAllocated(0, allocator);
            io_contract = validate_model_io_contract(input_count, valid_tensor_name(allocated_input_name.get()),
                                                     output_count, valid_tensor_name(allocated_output_name.get()));
            if (!io_contract.accepted) {
                error_message = tensor_contract_error_message(io_contract);
                blog(LOG_ERROR, "[obs-auto-framing] ONNX detector model contract rejected: %s", error_message.c_str());
                session.reset();
                return;
            }
            input_name = allocated_input_name.get();
            output_name = allocated_output_name.get();

            const int dynamic_input_default =
                config.model_family == ModelFamily::YoloExperimental ? default_yolo_input_size : default_input_size;
            input_contract = validate_input_tensor_contract(tensor_metadata(session->GetInputTypeInfo(0)),
                                                            dynamic_input_default, dynamic_input_default);
            if (!input_contract.accepted) {
                error_message = tensor_contract_error_message(input_contract);
                blog(LOG_ERROR, "[obs-auto-framing] ONNX detector model contract rejected: %s", error_message.c_str());
                session.reset();
                return;
            }
            const auto contract_kind = detector_contract_kind(config.model_family);
            output_contract =
                validate_output_tensor_contract(contract_kind, tensor_metadata(session->GetOutputTypeInfo(0)));
            if (output_contract.accepted && contract_kind == OnnxModelContractKind::YoloXPerson) {
                output_contract = validate_yolox_output_grid(output_contract, input_contract.input_width,
                                                             input_contract.input_height);
            }
            if (!output_contract.accepted) {
                error_message = tensor_contract_error_message(output_contract);
                blog(LOG_ERROR, "[obs-auto-framing] ONNX detector model contract rejected: %s", error_message.c_str());
                session.reset();
                return;
            }
            input_shape = input_contract.resolved_shape;
            output_shape = output_contract.resolved_shape;
            input_height = input_contract.input_height;
            input_width = input_contract.input_width;

            blog(LOG_INFO, "[obs-auto-framing] ONNX model loaded: %s provider=%s model_family=%s model_variant=%s",
                 config.model_path.c_str(), onnx_execution_provider_label(config.execution_provider),
                 model_family_display(config.model_family),
                 config.model_variant.empty() ? "(unspecified)" : config.model_variant.c_str());
            blog(LOG_INFO, "[obs-auto-framing] ONNX input tensor: name=%s shape=%s", input_name.c_str(),
                 format_shape(input_shape).c_str());
            blog(LOG_INFO, "[obs-auto-framing] ONNX output tensor[0]: name=%s shape=%s", output_name.c_str(),
                 format_shape(output_shape).c_str());
            blog(LOG_INFO, "[obs-auto-framing] ONNX Runtime initialization succeeded using %s",
                 onnx_execution_provider_label(config.execution_provider));
        } catch (const std::exception& exception) {
            if (session != nullptr) {
                error_message = "ONNX model contract inspection failed (metadata_access): required tensor metadata "
                                "could not be read safely.";
            } else {
                error_message = onnx_provider_initialization_error(config.execution_provider, exception.what());
            }
            blog(LOG_ERROR, "[obs-auto-framing] ONNX detector initialization failed: %s", error_message.c_str());
            session.reset();
        }
    }

    bool ready() const {
        return session != nullptr && !input_name.empty() && !output_name.empty() && input_contract.accepted &&
               output_contract.accepted;
    }
};

OnnxPersonDetector::OnnxPersonDetector(OnnxPersonDetectorConfig config)
    : impl_(std::make_unique<Impl>(std::move(config))) {}

OnnxPersonDetector::~OnnxPersonDetector() = default;

bool OnnxPersonDetector::ready() const { return impl_ != nullptr && impl_->ready(); }

const std::string& OnnxPersonDetector::error() const {
    static const std::string empty;
    return impl_ != nullptr ? impl_->error_message : empty;
}

std::vector<Detection> OnnxPersonDetector::detect(const Frame& frame, WorkerCancellationCoordinator* cancellation) {
#ifdef _WIN32
    if (!ensure_high_thread_qos_for_current_thread() && claim_thread_qos_failure_report())
        blog(LOG_WARNING, "[obs-auto-framing] thread QoS request failed; inference threads keep the Windows default");
#endif
    if (cancellation != nullptr && cancellation->stop_requested())
        return {};
    if (!ready()) {
        return {};
    }

    if (!frame.has_rgba()) {
        blog(LOG_WARNING, "[obs-auto-framing] ONNX detector received a frame without RGBA pixels");
        return {};
    }

    try {
        impl_->error_message.clear();
        LetterboxInfo letterbox;
        // detect() runs only on the session-owning worker; the local Ort::Value dies before the next fill.
        auto& input_tensor = impl_->input_tensor;
        const bool yolo = impl_->config.model_family == ModelFamily::YoloExperimental;
        if (!preprocess_rgba_to_chw(frame, impl_->input_width, impl_->input_height, letterbox, yolo,
                                    yolo ? 1.0f / 255.0f : 1.0f, cancellation, input_tensor))
            return {};
        if (cancellation != nullptr && cancellation->stop_requested())
            return {};
        const std::vector<int64_t>& input_shape = impl_->input_contract.resolved_shape;
        const TensorContractResult prepared_input =
            validate_prepared_input_buffer(impl_->input_contract, input_shape, input_tensor.size());
        if (!prepared_input.accepted) {
            impl_->error_message = tensor_contract_error_message(prepared_input);
            blog(LOG_ERROR, "[obs-auto-framing] ONNX detector model contract rejected: %s",
                 impl_->error_message.c_str());
            return {};
        }

        Ort::MemoryInfo memory_info = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
        Ort::Value input = Ort::Value::CreateTensor<float>(memory_info, input_tensor.data(), input_tensor.size(),
                                                           input_shape.data(), input_shape.size());

        std::array<const char*, 1> input_names{impl_->input_name.c_str()};
        std::array<const char*, 1> output_names{impl_->output_name.c_str()};

        OnnxRunCancellationScope run(cancellation);
        if (!run.can_run())
            return {};
        std::vector<Ort::Value> outputs =
            impl_->session->Run(run.run_options(), input_names.data(), &input, input_names.size(), output_names.data(),
                                output_names.size());
        if (run.cancellation_requested())
            return {};

        if (outputs.size() != 1) {
            const TensorContractResult output_count =
                validate_model_io_contract(1, true, outputs.size(), outputs.size() == 1);
            impl_->error_message = tensor_contract_error_message(output_count);
            blog(LOG_ERROR, "[obs-auto-framing] ONNX detector actual output contract rejected: %s",
                 impl_->error_message.c_str());
            return {};
        }
        if (!outputs.front().IsTensor()) {
            TensorMetadata metadata;
            metadata.value_kind = TensorValueKind::Other;
            const TensorContractResult actual =
                validate_output_tensor_contract(detector_contract_kind(impl_->config.model_family), metadata);
            impl_->error_message = tensor_contract_error_message(actual);
            blog(LOG_ERROR, "[obs-auto-framing] ONNX detector actual output contract rejected: %s",
                 impl_->error_message.c_str());
            return {};
        }

        Ort::TensorTypeAndShapeInfo output_info = outputs.front().GetTensorTypeAndShapeInfo();
        const std::vector<int64_t> shape = output_info.GetShape();
        const size_t element_count = output_info.GetElementCount();
        const TensorContractResult actual_output = validate_output_tensor_contract(
            detector_contract_kind(impl_->config.model_family),
            {TensorValueKind::Tensor, tensor_element_type(output_info.GetElementType()), shape}, element_count,
            &impl_->output_contract.resolved_shape);
        if (!actual_output.accepted) {
            impl_->error_message = tensor_contract_error_message(actual_output);
            blog(LOG_ERROR, "[obs-auto-framing] ONNX detector actual output contract rejected: %s",
                 impl_->error_message.c_str());
            return {};
        }
        const std::string actual_output_shapes = format_actual_output_shapes(outputs);
        if (actual_output_shapes != impl_->logged_actual_output_signature) {
            blog(LOG_INFO, "[obs-auto-framing] ONNX actual output tensor shape(s): %s model_family=%s model_variant=%s",
                 actual_output_shapes.c_str(), model_family_display(impl_->config.model_family),
                 impl_->config.model_variant.empty() ? "(unspecified)" : impl_->config.model_variant.c_str());
            impl_->logged_actual_output_signature = actual_output_shapes;
        }
        const float* output = outputs.front().GetTensorData<float>();

        const Size source_size{static_cast<float>(frame.width), static_cast<float>(frame.height)};
        if (impl_->config.model_family == ModelFamily::YoloExperimental) {
            YoloPostprocessConfig postprocess_config;
            postprocess_config.score_floor = impl_->config.score_floor;
            postprocess_config.nms_threshold = impl_->config.nms_threshold;
            postprocess_config.apply_nms = false;

            const YoloPostprocessResult result = postprocess_yolo_person_detections(
                output, shape, element_count, impl_->input_width, impl_->input_height, letterbox, source_size,
                postprocess_config, cancellation);
            if (cancellation != nullptr && cancellation->stop_requested())
                return {};

            blog(LOG_DEBUG,
                 "[obs-auto-framing] YOLO postprocess parser=%s raw_detections=%zu person_candidates=%zu "
                 "person_detections=%zu threshold=%.3f shape=%s",
                 yolo_output_parser_mode_display(result.parser_mode), result.raw_detection_count,
                 result.person_detection_count, result.detections.size(), postprocess_config.score_floor,
                 format_yolo_output_shape(shape).c_str());

            if (!result.supported) {
                impl_->error_message = result.error;
                blog(LOG_ERROR, "[obs-auto-framing] unsupported YOLO output shape: %s model_family=%s model_variant=%s",
                     result.error.c_str(), model_family_display(impl_->config.model_family),
                     impl_->config.model_variant.empty() ? "(unspecified)" : impl_->config.model_variant.c_str());
                return {};
            }

            return result.detections;
        }

        const size_t rows = actual_output.rows;
        const size_t features = actual_output.features;

        YoloXPostprocessConfig postprocess_config;
        postprocess_config.score_floor = impl_->config.score_floor;
        postprocess_config.nms_threshold = impl_->config.nms_threshold;
        postprocess_config.min_person_class_score = impl_->config.min_person_class_score;
        postprocess_config.min_person_class_margin = impl_->config.min_person_class_margin;
        postprocess_config.require_person_best_class = impl_->config.require_person_best_class;

        std::vector<Detection> detections = postprocess_yolox_person_detections(
            output, rows, features, element_count, impl_->input_width, impl_->input_height, letterbox, source_size,
            postprocess_config, cancellation);
        if (cancellation != nullptr && cancellation->stop_requested())
            return {};
        blog(LOG_DEBUG,
             "[obs-auto-framing] YOLOX postprocess raw_rows=%zu features=%zu person_detections=%zu threshold=%.3f "
             "shape=%s",
             rows, features, detections.size(), postprocess_config.score_floor, format_shape(shape).c_str());
        return detections;
    } catch (const std::exception& exception) {
        if (cancellation != nullptr && cancellation->stop_requested())
            return {};
        impl_->error_message = exception.what();
        const auto now_ns =
            std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch());
        if (const auto suppressed = impl_->inference_failure_logs.on_failure(static_cast<uint64_t>(now_ns.count())))
            blog(LOG_ERROR, "%s", onnx_inference_failure_log(impl_->error_message, *suppressed).c_str());
        return {};
    }
}

} // namespace autoframing
