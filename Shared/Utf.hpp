#pragma once

#include <string>
#include <string_view>

#ifdef _WIN32
#include <windows.h>
#include <climits>
#else
#include <filesystem>
#endif

namespace titan {
inline std::string utf8(std::wstring_view input) {
#ifdef _WIN32
    if (input.empty() || input.size() > INT_MAX) return {};
    const auto length = static_cast<int>(input.size());
    const int size = WideCharToMultiByte(CP_UTF8, 0, input.data(), length, nullptr, 0, nullptr, nullptr);
    if (!size) return {};
    std::string result(static_cast<std::size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, input.data(), length, result.data(), size, nullptr, nullptr);
    return result;
#else
    return std::filesystem::path(std::wstring(input)).string();
#endif
}

inline std::string ansi_utf8(std::string_view input) {
#ifdef _WIN32
    if (input.empty() || input.size() > INT_MAX) return {};
    const auto length = static_cast<int>(input.size());
    const int size = MultiByteToWideChar(CP_ACP, 0, input.data(), length, nullptr, 0);
    if (!size) return {};
    std::wstring wide(static_cast<std::size_t>(size), L'\0');
    MultiByteToWideChar(CP_ACP, 0, input.data(), length, wide.data(), size);
    return utf8(wide);
#else
    return std::string(input);
#endif
}
}

