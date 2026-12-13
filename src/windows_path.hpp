#pragma once

#include <string>

namespace autoframing {

enum class WindowsPathConversionError {
    None,
    Empty,
    EmbeddedNul,
    InputTooLong,
    InvalidUtf8,
    ConversionFailed,
    UnsupportedPlatform,
};

struct WindowsPathConversion {
    std::wstring path;
    WindowsPathConversionError error = WindowsPathConversionError::None;
    unsigned long system_error = 0;

    bool valid() const { return error == WindowsPathConversionError::None; }
};

WindowsPathConversion strict_utf8_to_windows_path(const std::string& utf8_path);
std::string windows_path_conversion_error_message(const WindowsPathConversion& conversion);

} // namespace autoframing
