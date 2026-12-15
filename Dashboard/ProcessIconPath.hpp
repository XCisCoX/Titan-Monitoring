#pragma once

#include <windows.h>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace titan::dashboard::detail {

inline bool icon_path_starts_with(std::wstring_view value, std::wstring_view prefix) noexcept {
    return value.size() >= prefix.size() && CompareStringOrdinal(value.data(), static_cast<int>(prefix.size()),
        prefix.data(), static_cast<int>(prefix.size()), TRUE) == CSTR_EQUAL;
}

inline bool dos_icon_path(std::wstring_view path) noexcept {
    return path.size() >= 7 && ((path[0] >= L'A' && path[0] <= L'Z') || (path[0] >= L'a' && path[0] <= L'z')) &&
        path[1] == L':' && path[2] == L'\\' && path.find_first_of(L":/?*\r\n", 3) == std::wstring_view::npos;
}

// Render-thread validation is lexical only. Volume and filesystem work belongs
// to the icon worker, never to the process-table render loop.
inline bool process_icon_path_candidate(std::wstring_view path) noexcept {
    if (path.size() < 7 || path.size() >= 32767 || path.find(L'\0') != std::wstring_view::npos ||
        !icon_path_starts_with(path.substr(path.size() - 4), L".exe")) return false;
    if (icon_path_starts_with(path,L"\\??\\") || icon_path_starts_with(path,L"\\\\?\\")) path.remove_prefix(4);
    if (dos_icon_path(path)) return true;
    return (icon_path_starts_with(path,L"\\Device\\") || icon_path_starts_with(path,L"\\SystemRoot\\")) &&
        path.find_first_of(L":/?*\r\n") == std::wstring_view::npos;
}

inline std::optional<std::wstring> normalize_process_icon_path(std::wstring_view path) {
    if (!process_icon_path_candidate(path)) return std::nullopt;
    if (icon_path_starts_with(path,L"\\??\\") || icon_path_starts_with(path,L"\\\\?\\")) path.remove_prefix(4);
    if (dos_icon_path(path)) return std::wstring(path);
    constexpr std::wstring_view system_root=L"\\SystemRoot\\";
    if (icon_path_starts_with(path,system_root)) {
        wchar_t windows[MAX_PATH]{};
        const auto count=GetWindowsDirectoryW(windows,MAX_PATH);
        if (!count || count >= MAX_PATH) return std::nullopt;
        return std::wstring(windows,count)+L'\\'+std::wstring(path.substr(system_root.size()));
    }
    // Driver snapshots use native device names. Match a complete volume prefix
    // (Volume3 must not match Volume30), retaining the longest local match.
    const auto drives=GetLogicalDrives();
    std::vector<wchar_t> target(32768);
    std::wstring result;
    std::size_t matched{};
    for (unsigned index=0;index<26;++index) {
        if (!(drives & (1UL << index))) continue;
        const wchar_t drive[]{static_cast<wchar_t>(L'A'+index),L':',L'\0'};
        if (!QueryDosDeviceW(drive,target.data(),static_cast<DWORD>(target.size()))) continue;
        const std::wstring_view native(target.data());
        if (native.size()<=matched || path.size()<=native.size() || path[native.size()]!=L'\\' ||
            !icon_path_starts_with(path,native)) continue;
        const wchar_t root[]{drive[0],L':',L'\\',L'\0'};
        if (GetDriveTypeW(root)!=DRIVE_FIXED) continue;
        result=std::wstring(drive)+std::wstring(path.substr(native.size()));
        matched=native.size();
    }
    return result.empty()?std::nullopt:std::optional<std::wstring>(std::move(result));
}

}
