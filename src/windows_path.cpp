#include "windows_path.hpp"

#include <limits>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace autoframing {

WindowsPathConversion strict_utf8_to_windows_path(const std::string& utf8_path) {
    if (utf8_path.empty()) {
        return {{}, WindowsPathConversionError::Empty};
    }
    if (utf8_path.find('\0') != std::string::npos) {
        return {{}, WindowsPathConversionError::EmbeddedNul};
    }
#ifdef _WIN32
    if (utf8_path.size() > static_cast<size_t>(std::numeric_limits<int>::max())) {
        return {{}, WindowsPathConversionError::InputTooLong};
    }

    const int input_size = static_cast<int>(utf8_path.size());
    const int required = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8_path.data(), input_size, nullptr, 0);
    if (required <= 0) {
        return {{}, WindowsPathConversionError::InvalidUtf8, GetLastError()};
    }

    WindowsPathConversion conversion;
    conversion.path.resize(static_cast<size_t>(required));
    const int written = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8_path.data(), input_size,
                                            conversion.path.data(), required);
    if (written != required) {
        conversion.path.clear();
        conversion.error = WindowsPathConversionError::ConversionFailed;
        conversion.system_error = written <= 0 ? GetLastError() : 0;
    }
    return conversion;
#else
    return {{}, WindowsPathConversionError::UnsupportedPlatform};
#endif
}

std::string windows_path_conversion_error_message(const WindowsPathConversion& conversion) {
    switch (conversion.error) {
    case WindowsPathConversionError::None:
        return {};
    case WindowsPathConversionError::Empty:
        return "Invalid model path: path is empty.";
    case WindowsPathConversionError::EmbeddedNul:
        return "Invalid model path: path contains an embedded NUL byte.";
    case WindowsPathConversionError::InputTooLong:
        return "Invalid model path: UTF-8 path is too long for Windows conversion.";
    case WindowsPathConversionError::InvalidUtf8:
        return "Invalid model path: path contains malformed UTF-8 encoding.";
    case WindowsPathConversionError::ConversionFailed:
        return "Invalid model path: UTF-8 to UTF-16 conversion failed.";
    case WindowsPathConversionError::UnsupportedPlatform:
        return "Windows model-path conversion is unavailable on this platform.";
    }
    return "Invalid model path: UTF-8 to UTF-16 conversion failed.";
}

} // namespace autoframing
