#pragma once

#include <windows.h>

#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>

struct ID3D11Device;

namespace titan::dashboard {

enum class FileDialog { open_trace, record_trace, export_csv, open_packet, save_packet, tls_key_log };
std::optional<std::wstring> choose_file(HWND owner, FileDialog purpose);
std::optional<std::wstring> choose_folder(HWND owner, const std::wstring& initial = {});
std::wstring default_recordings_folder();
bool is_administrator() noexcept;
DWORD launch_elevated_capture(HWND owner, const std::wstring& output, unsigned selection);
DWORD launch_report_viewer(HWND owner, const std::wstring& path = {});
void configure_report_viewer(bool enabled);
std::wstring windows_error(DWORD error);
DWORD run_elevated_dashboard_action(const std::wstring& arguments, DWORD& action_status);
void set_theme(HWND window, bool dark);

struct UiFrameStats {
    double build_ms{};
    double interval_ms{};
    double frames_per_second{};
    std::uint64_t rendered_frames{};
    bool available{};
};
// Diagnostic output is optional. Read frame statistics from the UI thread.
void configure_metrics(std::wstring path);
UiFrameStats ui_frame_stats() noexcept;

int run_native(HINSTANCE instance, const std::function<void(HWND, ID3D11Device*)>& frame,
               std::chrono::milliseconds smoke_duration);

}
