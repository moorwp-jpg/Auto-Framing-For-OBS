#include "windows_path.hpp"

#include <iostream>
#include <stdexcept>
#include <string>

using namespace autoframing;

namespace {

void require(bool condition, const std::string& message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void require_path(const std::string& utf8, const std::wstring& expected, const std::string& message) {
    const WindowsPathConversion conversion = strict_utf8_to_windows_path(utf8);
    require(conversion.valid(), message + " converts");
    require(conversion.path == expected, message + " preserves UTF-16 code units");
    require(conversion.path.empty() || conversion.path.back() != L'\0', message + " has no counted trailing NUL");
}

void require_invalid(const std::string& utf8, WindowsPathConversionError expected, const std::string& message) {
    const WindowsPathConversion conversion = strict_utf8_to_windows_path(utf8);
    require(!conversion.valid(), message + " rejects input");
    require(conversion.error == expected, message + " reports the expected error category");
    require(conversion.path.empty(), message + " returns no partial path");
    require(windows_path_conversion_error_message(conversion).find("Invalid model path:") == 0,
            message + " has a stable sanitized diagnostic");
}

void valid_utf8_paths_preserve_exact_windows_text() {
    require_path("C:\\models\\person.onnx", L"C:\\models\\person.onnx", "ASCII absolute path");
    require_path("C:\\models\\space, punctuation!\\pose-model.onnx",
                 L"C:\\models\\space, punctuation!\\pose-model.onnx", "spaces and punctuation");
    require_path(std::string{"C:\\m"} + "\xC3\xB3" + "d" + "\xC3\xA8" + "les\\person.onnx",
                 std::wstring{L'C', L':', L'\\', L'm', 0x00F3, L'd', 0x00E8, L'l', L'e', L's', L'\\',
                              L'p', L'e', L'r',  L's', L'o',   L'n', L'.',   L'o', L'n', L'n', L'x'},
                 "accented Latin path");
    require_path(std::string{"C:\\"} + "\xE6\xA8\xA1\xE5\x9E\x8B" + "\\" + "\xE4\xBA\xBA\xE7\x89\xA9" + ".onnx",
                 std::wstring{L'C', L':', L'\\', 0x6A21, 0x578B, L'\\', 0x4EBA, 0x7269, L'.', L'o', L'n', L'n', L'x'},
                 "CJK path");
    require_path(std::string{"C:\\models\\"} + "\xF0\x9F\x98\x80" + ".onnx",
                 std::wstring{L'C', L':', L'\\', L'm', L'o', L'd', L'e', L'l', L's', L'\\', 0xD83D, 0xDE00, L'.', L'o',
                              L'n', L'n', L'x'},
                 "supplementary Unicode path");
    require_path("models\\relative.onnx", L"models\\relative.onnx", "relative path");
    require_path("D:\\models\\drive.onnx", L"D:\\models\\drive.onnx", "drive-letter path");
    require_path("\\\\server\\share\\model.onnx", L"\\\\server\\share\\model.onnx", "UNC path");
    require_path("\\\\?\\C:\\already-extended\\model.onnx", L"\\\\?\\C:\\already-extended\\model.onnx",
                 "extended path prefix");
}

void malformed_utf8_and_nul_are_rejected_without_stale_output() {
    require_invalid({}, WindowsPathConversionError::Empty, "empty path");
    require_invalid(std::string{"C:\\model"} + '\0' + ".onnx", WindowsPathConversionError::EmbeddedNul,
                    "embedded NUL path");
    require_invalid(std::string{"C:\\"} + static_cast<char>(0x80), WindowsPathConversionError::InvalidUtf8,
                    "lone continuation byte");
    require_invalid(std::string{"C:\\"} + static_cast<char>(0xE2) + static_cast<char>(0x82),
                    WindowsPathConversionError::InvalidUtf8, "truncated multibyte sequence");
    require_invalid(std::string{"C:\\"} + static_cast<char>(0xC0) + static_cast<char>(0xAF),
                    WindowsPathConversionError::InvalidUtf8, "overlong encoding");
    require_invalid(std::string{"C:\\"} + static_cast<char>(0xED) + static_cast<char>(0xA0) + static_cast<char>(0x80),
                    WindowsPathConversionError::InvalidUtf8, "UTF-8 surrogate encoding");
    require_invalid(std::string{"C:\\"} + static_cast<char>(0xF4) + static_cast<char>(0x90) + static_cast<char>(0x80) +
                        static_cast<char>(0x80),
                    WindowsPathConversionError::InvalidUtf8, "code point above Unicode maximum");

    WindowsPathConversion conversion = strict_utf8_to_windows_path("C:\\models\\good.onnx");
    require(conversion.valid() && !conversion.path.empty(), "successful conversion initializes a result");
    conversion = strict_utf8_to_windows_path(std::string{"bad"} + '\0' + ".onnx");
    require(!conversion.valid() && conversion.path.empty(), "failed replacement cannot expose a previous path");
}

} // namespace

int main() {
    try {
        valid_utf8_paths_preserve_exact_windows_text();
        malformed_utf8_and_nul_are_rejected_without_stale_output();
    } catch (const std::exception& error) {
        std::cerr << "windows_path_tests failed: " << error.what() << '\n';
        return 1;
    }
    std::cout << "windows_path_tests passed\n";
    return 0;
}
