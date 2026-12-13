#pragma once

#include <windows.h>

#include <chrono>
#include <functional>
#include <optional>
#include <string>

struct ID3D11Device;

namespace titan::dashboard {

enum class FileDialog { open_trace, record_trace, export_csv, open_packet, save_packet, tls_key_log };
std::optional<std::wstring> choose_file(HWND owner, FileDialog purpose);
std::wstring windows_error(DWORD error);
DWORD run_elevated_dashboard_action(const std::wstring& arguments, DWORD& action_status);
void set_theme(HWND window, bool dark);

int run_native(HINSTANCE instance, const std::function<void(HWND, ID3D11Device*)>& frame,
               std::chrono::milliseconds smoke_duration);

}
