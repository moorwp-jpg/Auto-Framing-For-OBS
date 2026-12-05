#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace autoframing {

// Central limits are deliberately close to supported presenter models rather than general ONNX maxima. All byte
// limits describe float32 payload bytes and exclude provider-owned internal graph allocations.
struct OnnxTensorContractLimits {
    static constexpr size_t max_tensor_rank = 4;           // axes
    static constexpr size_t max_model_inputs = 1;          // tensors
    static constexpr size_t max_model_outputs = 1;         // tensors
    static constexpr int64_t max_input_width = 1280;       // pixels
    static constexpr int64_t max_input_height = 1280;      // pixels
    static constexpr size_t max_input_elements = 4915200;  // 1 x 3 x 1280 x 1280 float elements
    static constexpr size_t max_input_bytes = 19660800;    // 18.75 MiB of float32 input
    static constexpr size_t max_output_rows = 10000;       // decoded/grid candidate rows
    static constexpr size_t max_output_features = 256;     // values per candidate row
    static constexpr size_t max_output_elements = 1000000; // float elements
    static constexpr size_t max_output_bytes = 4000000;    // about 3.81 MiB of float32 output
};

enum class OnnxModelContractKind {
    YoloXPerson,
    YoloEndToEndPerson,
    YoloPose,
};

enum class TensorValueKind {
    Tensor,
    Other,
};

enum class TensorElementType {
    Float32,
    Other,
};

enum class TensorLayout {
    None,
    Nchw,
    YoloXRowsFeatures,
    YoloXBatchRowsFeatures,
    YoloEndToEnd,
    YoloPose,
};

enum class TensorContractReason {
    None,
    InputCount,
    OutputCount,
    InputName,
    OutputName,
    NotTensor,
    NotFloat32,
    Rank,
    Batch,
    Channels,
    DynamicDimension,
    InvalidDimension,
    DimensionTooLarge,
    ArithmeticOverflow,
    ElementLimit,
    ByteLimit,
    Rows,
    Features,
    UnsupportedLayout,
    ActualShapeMismatch,
    ActualElementCountMismatch,
    PreparedInputMismatch,
};

struct TensorMetadata {
    TensorValueKind value_kind = TensorValueKind::Other;
    TensorElementType element_type = TensorElementType::Other;
    std::vector<int64_t> shape;
};

struct TensorContractResult {
    bool accepted = false;
    TensorContractReason reason = TensorContractReason::None;
    std::string detail;
    std::vector<int64_t> resolved_shape;
    TensorLayout layout = TensorLayout::None;
    int input_width = 0;
    int input_height = 0;
    size_t rows = 0;
    size_t features = 0;
    size_t element_count = 0;
    size_t byte_count = 0;
};

const char* tensor_contract_reason_code(TensorContractReason reason) noexcept;
std::string tensor_contract_error_message(const TensorContractResult& result);

bool checked_tensor_size_multiply(size_t left, size_t right, size_t& product) noexcept;
bool checked_positive_dimension_to_size(int64_t dimension, size_t& value) noexcept;
bool checked_positive_dimension_to_int(int64_t dimension, int& value) noexcept;
bool valid_tensor_name(const char* name) noexcept;
TensorContractResult validate_float_tensor_budget(size_t elements, size_t maximum_elements, size_t maximum_bytes);

TensorContractResult validate_model_io_contract(size_t input_count, bool input_name_valid, size_t output_count,
                                                bool output_name_valid);
TensorContractResult validate_input_tensor_contract(const TensorMetadata& metadata, int default_width,
                                                    int default_height);
TensorContractResult validate_output_tensor_contract(OnnxModelContractKind model, const TensorMetadata& metadata,
                                                     std::optional<size_t> actual_element_count = std::nullopt,
                                                     const std::vector<int64_t>* initialization_shape = nullptr);
TensorContractResult validate_yolox_output_grid(const TensorContractResult& output_contract, int input_width,
                                                int input_height);
TensorContractResult validate_yolox_parser_buffer(size_t rows, size_t features, size_t actual_element_count);
TensorContractResult validate_prepared_input_buffer(const TensorContractResult& input_contract,
                                                    const std::vector<int64_t>& runtime_shape,
                                                    size_t actual_element_count);

} // namespace autoframing
