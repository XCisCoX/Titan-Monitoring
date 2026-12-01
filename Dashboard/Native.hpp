#pragma once

#include <windows.h>

#include <chrono>
#include <functional>
#include <optional>
#include <string>

namespace titan::dashboard {

enum class FileDialog { open_trace, record_trace, export_csv };
std::optional<std::wstring> choose_file(HWND owner, FileDialog purpose);
std::wstring windows_error(DWORD error);
void set_theme(HWND window, bool dark);

int run_native(HINSTANCE instance, const std::function<void(HWND)>& frame,
               std::chrono::milliseconds smoke_duration);

}
