#include "Native.hpp"
#include "Dashboard/Theme.hpp"

#include "Shared/Utf.hpp"

#include <commdlg.h>
#include <d3d11.h>
#include <dwmapi.h>
#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <imgui.h>
#include <imgui_impl_dx11.h>
#include <imgui_impl_win32.h>
#include <implot.h>

#include <array>
#include <algorithm>
#include <filesystem>
#include <cmath>
#include <deque>
#include <fstream>
#include <iomanip>
#include <locale>
#include <sstream>
#include <utility>
#include <vector>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

namespace titan::dashboard {
static bool report_viewer_window{};
void configure_report_viewer(bool enabled) { report_viewer_window = enabled; }
DWORD launch_report_viewer(HWND owner, const std::wstring& path) {
    if (path.find(L'"') != std::wstring::npos) return ERROR_INVALID_NAME;
    wchar_t current[32768]{};
    const auto length = GetModuleFileNameW(nullptr, current, static_cast<DWORD>(std::size(current)));
    if (!length || length >= std::size(current)) return ERROR_BAD_PATHNAME;
    const auto executable = (std::filesystem::path(current).parent_path() / L"TitanReportViewer.exe").wstring();
    const auto arguments = path.empty() ? std::wstring{} : L"--open \"" + path + L"\"";
    SHELLEXECUTEINFOW request{}; request.cbSize = sizeof(request); request.hwnd = owner;
    request.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC;
    request.lpFile = executable.c_str(); request.lpParameters = arguments.c_str(); request.nShow = SW_SHOWNORMAL;
    if (!ShellExecuteExW(&request)) return GetLastError();
    if (request.hProcess) CloseHandle(request.hProcess);
    return ERROR_SUCCESS;
}
bool is_administrator() noexcept {
    HANDLE token{};
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
    TOKEN_ELEVATION elevation{};
    DWORD length{};
    const bool elevated = GetTokenInformation(token, TokenElevation, &elevation, sizeof(elevation), &length) &&
        elevation.TokenIsElevated;
    CloseHandle(token);
    return elevated;
}

DWORD launch_elevated_capture(HWND owner, const std::wstring& output, unsigned selection) {
    // Paths are a single quoted Windows argument; quotes cannot occur in a valid filename.
    if (output.empty() || output.find(L'"') != std::wstring::npos) return ERROR_INVALID_NAME;
    wchar_t executable[32768]{};
    const auto length = GetModuleFileNameW(nullptr, executable, static_cast<DWORD>(std::size(executable)));
    if (!length || length >= std::size(executable)) return ERROR_BAD_PATHNAME;
    const auto initialized = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    struct Apartment {
        HRESULT initialized;
        ~Apartment() { if (SUCCEEDED(initialized)) CoUninitialize(); }
    } apartment{initialized};
    const auto arguments = L"--record-capture \"" + output + L"\" " + std::to_wstring(selection);
    SHELLEXECUTEINFOW request{};
    request.cbSize = sizeof(request);
    request.hwnd = owner;
    request.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC;
    request.lpVerb = L"runas";
    request.lpFile = executable;
    request.lpParameters = arguments.c_str();
    request.nShow = SW_SHOWNORMAL;
    if (!ShellExecuteExW(&request)) return GetLastError();
    if (request.hProcess) CloseHandle(request.hProcess);
    return ERROR_SUCCESS;
}

std::wstring default_recordings_folder() {
    PWSTR documents{};
    const auto result = SHGetKnownFolderPath(FOLDERID_Documents, KF_FLAG_DEFAULT, nullptr, &documents);
    if (FAILED(result)) return {};
    const auto path = (std::filesystem::path(documents) / L"TitanMonitorRecords").wstring();
    CoTaskMemFree(documents);
    return path;
}

std::optional<std::wstring> choose_folder(HWND owner, const std::wstring& initial) {
    const auto apartment = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    std::optional<std::wstring> result;
    Microsoft::WRL::ComPtr<IFileOpenDialog> dialog;
    if (SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog)))) {
        dialog->SetOptions(FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | FOS_NOCHANGEDIR);
        dialog->SetTitle(L"Choose TITAN recordings folder");
        Microsoft::WRL::ComPtr<IShellItem> folder;
        if (!initial.empty() && SUCCEEDED(SHCreateItemFromParsingName(initial.c_str(), nullptr, IID_PPV_ARGS(&folder))))
            dialog->SetFolder(folder.Get());
        if (SUCCEEDED(dialog->Show(owner)) && SUCCEEDED(dialog->GetResult(&folder))) {
            PWSTR path{};
            if (SUCCEEDED(folder->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
                result = path;
                CoTaskMemFree(path);
            }
        }
    }
    dialog.Reset();
    if (SUCCEEDED(apartment)) CoUninitialize();
    return result;
}
DWORD run_elevated_dashboard_action(const std::wstring& arguments, DWORD& action_status) {
    std::wstring executable(32768, L'\0');
    const auto length = GetModuleFileNameW(nullptr, executable.data(), static_cast<DWORD>(executable.size()));
    if (!length || length >= executable.size()) return ERROR_BAD_PATHNAME;
    executable.resize(length);

    const auto initialized = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    struct Apartment {
        HRESULT initialized;
        ~Apartment() { if (SUCCEEDED(initialized)) CoUninitialize(); }
    } apartment{initialized};
    SHELLEXECUTEINFOW request{};
    request.cbSize = sizeof(request);
    request.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
    request.lpVerb = L"runas";
    request.lpFile = executable.c_str();
    request.lpParameters = arguments.c_str();
    request.nShow = SW_HIDE;
    if (!ShellExecuteExW(&request)) return GetLastError();
    if (!request.hProcess) return ERROR_INVALID_HANDLE;
    const auto wait = WaitForSingleObject(request.hProcess, 30000);
    DWORD status{};
    if (wait == WAIT_OBJECT_0) {
        if (!GetExitCodeProcess(request.hProcess, &action_status)) status = GetLastError();
    } else {
        status = wait == WAIT_TIMEOUT ? ERROR_TIMEOUT : GetLastError();
    }
    CloseHandle(request.hProcess);
    return status;
}

namespace {

using Microsoft::WRL::ComPtr;

constexpr wchar_t window_class[] = L"TitanKernelObservatoryDashboard";
constexpr wchar_t application_name[] = L"TITAN Monitor";
using Clock = std::chrono::steady_clock;

bool dark_theme = true;
float applied_dpi = 1.f;
std::wstring metrics_path;
UiFrameStats frame_statistics;

struct FrameMeasurements {
    std::deque<double> build, interval;
    std::uint64_t inactive_frames{}, occlusion_tests{}, hidden_waits{}, minimized_waits{};
    double first_render_ms{};
    static void retain(std::deque<double>& values, double value) {
        if (values.size() == 4096) values.pop_front();
        values.push_back(value);
    }
    static double percentile(const std::deque<double>& values, double quantile) {
        if (values.empty()) return 0.;
        std::vector<double> sorted(values.begin(), values.end());
        std::sort(sorted.begin(), sorted.end());
        return sorted[static_cast<std::size_t>(std::ceil(quantile * sorted.size())) - 1];
    }
    static std::string statistic(const std::deque<double>& values, double quantile) {
        if (values.empty()) return "null";
        std::ostringstream result;
        result.imbue(std::locale::classic());
        result << std::setprecision(9) << percentile(values, quantile);
        return result.str();
    }
    bool write() const {
        if (metrics_path.empty()) return true;
        std::ofstream output(std::filesystem::path(metrics_path), std::ios::binary);
        if (!output) return false;
        output.imbue(std::locale::classic());
        output << std::setprecision(9)
               << "{\n  \"schema\": 1,\n  \"timing_kind\": \"wall time; frame build excludes Present/vsync\","
               << "\n  \"native_start_to_first_render_ms\": "
               << (frame_statistics.rendered_frames ? std::to_string(first_render_ms) : "null")
               << ",\n  \"rendered_frames\": " << frame_statistics.rendered_frames
               << ",\n  \"retained_frame_samples\": " << build.size()
               << ",\n  \"inactive_frames\": " << inactive_frames
               << ",\n  \"occlusion_tests\": " << occlusion_tests
               << ",\n  \"hidden_waits\": " << hidden_waits
               << ",\n  \"minimized_waits\": " << minimized_waits
               << ",\n  \"dpi_scale\": " << applied_dpi
               << ",\n  \"build_wall_ms_p50\": " << statistic(build, .50)
               << ",\n  \"build_wall_ms_p95\": " << statistic(build, .95)
               << ",\n  \"build_wall_ms_p99\": " << statistic(build, .99)
               << ",\n  \"frame_interval_ms_p50\": " << statistic(interval, .50)
               << ",\n  \"frame_interval_ms_p95\": " << statistic(interval, .95)
               << ",\n  \"frame_interval_ms_p99\": " << statistic(interval, .99);
        const auto array = [&](const char* name, const std::deque<double>& values) {
            output << ",\n  \"" << name << "\": [";
            bool first = true;
            for (const auto value : values) {
                if (!first) output << ',';
                output << value;
                first = false;
            }
            output << ']';
        };
        array("build_wall_ms_samples", build);
        array("frame_interval_ms_samples", interval);
        output << "\n}\n";
        return output.good();
    }
};

class Renderer {
public:
    HRESULT initialize(HWND window) {
        DXGI_SWAP_CHAIN_DESC descriptor{};
        descriptor.BufferCount = 2;
        descriptor.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        descriptor.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        descriptor.OutputWindow = window;
        descriptor.SampleDesc.Count = 1;
        descriptor.Windowed = TRUE;
        descriptor.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        const D3D_FEATURE_LEVEL levels[]{D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0,
                                        D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0};
        HRESULT result = create(descriptor, D3D_DRIVER_TYPE_HARDWARE, levels, ARRAYSIZE(levels));
        if (FAILED(result)) {
            result = create(descriptor, D3D_DRIVER_TYPE_WARP, levels, ARRAYSIZE(levels));
        }
        return FAILED(result) ? result : attach_target();
    }

    HRESULT resize(UINT width, UINT height) {
        context->OMSetRenderTargets(0, nullptr, nullptr);
        target_.Reset();
        const auto result = swap_chain->ResizeBuffers(0, width, height, DXGI_FORMAT_UNKNOWN, 0);
        return FAILED(result) ? result : attach_target();
    }

    void clear() const {
        const auto color = ImGui::GetStyleColorVec4(ImGuiCol_WindowBg);
        const float background[]{color.x, color.y, color.z, 1.0f};
        auto* const target = target_.Get();
        context->OMSetRenderTargets(1, &target, nullptr);
        context->ClearRenderTargetView(target, background);
    }

    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<IDXGISwapChain> swap_chain;

private:
    HRESULT create(DXGI_SWAP_CHAIN_DESC& descriptor, D3D_DRIVER_TYPE type,
                   const D3D_FEATURE_LEVEL* levels, UINT count) {
        return D3D11CreateDeviceAndSwapChain(nullptr, type, nullptr, 0, levels, count,
            D3D11_SDK_VERSION, &descriptor, swap_chain.ReleaseAndGetAddressOf(),
            device.ReleaseAndGetAddressOf(), nullptr, context.ReleaseAndGetAddressOf());
    }

    HRESULT attach_target() {
        ComPtr<ID3D11Texture2D> back_buffer;
        auto result = swap_chain->GetBuffer(0, IID_PPV_ARGS(back_buffer.GetAddressOf()));
        if (SUCCEEDED(result)) {
            result = device->CreateRenderTargetView(back_buffer.Get(), nullptr,
                                                    target_.ReleaseAndGetAddressOf());
        }
        return result;
    }

    ComPtr<ID3D11RenderTargetView> target_;
};

struct WindowState {
    UINT width{};
    UINT height{};
    bool minimized{};
};

LRESULT CALLBACK window_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    if (message == WM_NCCREATE) {
        const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lparam);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
    }
    if (ImGui_ImplWin32_WndProcHandler(window, message, wparam, lparam)) {
        return 1;
    }
    auto* state = reinterpret_cast<WindowState*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    switch (message) {
    case WM_SIZE:
        if (state) {
            state->minimized = wparam == SIZE_MINIMIZED;
            if (!state->minimized) {
                state->width = LOWORD(lparam);
                state->height = HIWORD(lparam);
            }
        }
        return 0;
    case WM_DPICHANGED: {
        const auto* suggested = reinterpret_cast<const RECT*>(lparam);
        SetWindowPos(window, nullptr, suggested->left, suggested->top, suggested->right - suggested->left,
                     suggested->bottom - suggested->top, SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    default:
        return DefWindowProcW(window, message, wparam, lparam);
    }
}

std::string settings_path() {
    std::array<wchar_t, 32768> local{};
    const auto size = GetEnvironmentVariableW(L"LOCALAPPDATA", local.data(),
                                               static_cast<DWORD>(local.size()));
    if (!size || size >= local.size()) {
        return {};
    }
    const auto folder = std::filesystem::path(local.data()) / L"TitanObservatory";
    std::error_code error;
    std::filesystem::create_directories(folder, error);
    if (error) return {};
    if (report_viewer_window && !std::filesystem::exists(folder / L"report-viewer.ini", error))
        std::filesystem::copy_file(folder / L"dashboard.ini", folder / L"report-viewer.ini", std::filesystem::copy_options::skip_existing, error);
    // Missing initial layout is normal; ImGui will create it on exit.
    if (report_viewer_window) error.clear();
    return error ? std::string{} : utf8((folder / (report_viewer_window ? L"report-viewer.ini" : L"dashboard.ini")).wstring());
}

void configure_font(float scale) {
    wchar_t system_path[MAX_PATH]{};
    const auto length = GetWindowsDirectoryW(system_path, ARRAYSIZE(system_path));
    auto& io = ImGui::GetIO();
    // The interface uses punctuation outside Latin-1 (em dash for unavailable
    // readings, middle dot between facts, arrows and range dashes). Without
    // these ranges the atlas would draw a replacement glyph instead.
    static ImVector<ImWchar> ranges;
    if (ranges.empty()) {
        ImFontGlyphRangesBuilder builder;
        builder.AddRanges(io.Fonts->GetGlyphRangesDefault());
        builder.AddText("—–…·×→←↑↓≥≤±°≈");
        builder.BuildRanges(&ranges);
    }
    ImFont* normal{};
    ImFont* mono{};
    ImFont* display{};
    if (length && length < ARRAYSIZE(system_path)) {
        const auto folder = std::filesystem::path(system_path) / L"Fonts";
        const auto font_path = folder / L"segoeui.ttf";
        std::error_code error;
        if (std::filesystem::is_regular_file(font_path, error)) {
            normal = io.Fonts->AddFontFromFileTTF(utf8(font_path.wstring()).c_str(), 16.0f * scale,
                nullptr, ranges.Data);
        }
        const auto mono_path = folder / L"consola.ttf";
        if (std::filesystem::is_regular_file(mono_path, error)) {
            mono = io.Fonts->AddFontFromFileTTF(utf8(mono_path.wstring()).c_str(), 16.0f * scale,
                nullptr, ranges.Data);
        }
        const auto display_path = folder / L"seguisb.ttf";
        if (std::filesystem::is_regular_file(display_path, error)) {
            display = io.Fonts->AddFontFromFileTTF(utf8(display_path.wstring()).c_str(), 32.0f * scale,
                nullptr, ranges.Data);
        }
    }
    if (!normal) {
        ImFontConfig configuration;
        configuration.SizePixels = 16.0f * scale;
        normal = io.Fonts->AddFontDefault(&configuration);
    }
    ui::set_fonts(normal, mono ? mono : normal, display);
}

// Decodes the packaged brand mark into a mip-mapped GPU texture. The texture
// is retained for the process lifetime and registered with the theme so every
// workspace can draw the same identity. Failure is non-fatal: the header falls
// back to the primitive mark drawn by ui::brand_mark.
bool load_brand_texture(ID3D11Device* device, ID3D11DeviceContext* context) {
    if (!device || !context) return false;
    const auto resource = FindResourceW(nullptr, L"TITAN_LOGO", RT_RCDATA);
    if (!resource) return false;
    const auto size = SizeofResource(nullptr, resource);
    const auto loaded = LoadResource(nullptr, resource);
    const auto* bytes = loaded ? static_cast<const BYTE*>(LockResource(loaded)) : nullptr;
    if (!bytes || !size) return false;

    const auto com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    struct Apartment {
        HRESULT result;
        ~Apartment() { if (SUCCEEDED(result)) CoUninitialize(); }
    } apartment{com};

    ComPtr<IStream> stream;
    if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &stream))) return false;
    ULONG written{};
    if (FAILED(stream->Write(bytes, size, &written)) || written != size) return false;
    LARGE_INTEGER beginning{};
    if (FAILED(stream->Seek(beginning, STREAM_SEEK_SET, nullptr))) return false;

    ComPtr<IWICImagingFactory> factory;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory2, nullptr, CLSCTX_INPROC_SERVER,
            IID_PPV_ARGS(factory.GetAddressOf()))) &&
        FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
            IID_PPV_ARGS(factory.GetAddressOf())))) return false;
    ComPtr<IWICBitmapDecoder> decoder;
    if (FAILED(factory->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnLoad, &decoder)))
        return false;
    ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(decoder->GetFrame(0, &frame))) return false;
    ComPtr<IWICFormatConverter> converter;
    if (FAILED(factory->CreateFormatConverter(&converter))) return false;
    if (FAILED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone,
            nullptr, 0., WICBitmapPaletteTypeCustom))) return false;
    UINT width{}, height{};
    if (FAILED(converter->GetSize(&width, &height)) || !width || !height) return false;
    std::vector<BYTE> pixels(static_cast<std::size_t>(width) * height * 4);
    if (FAILED(converter->CopyPixels(nullptr, width * 4, static_cast<UINT>(pixels.size()), pixels.data())))
        return false;

    D3D11_TEXTURE2D_DESC description{};
    description.Width = width;
    description.Height = height;
    description.MipLevels = 0;
    description.ArraySize = 1;
    description.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    description.SampleDesc = {1, 0};
    description.Usage = D3D11_USAGE_DEFAULT;
    description.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    description.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
    ComPtr<ID3D11Texture2D> texture;
    if (FAILED(device->CreateTexture2D(&description, nullptr, &texture))) return false;
    context->UpdateSubresource(texture.Get(), 0, nullptr, pixels.data(), width * 4, 0);

    D3D11_SHADER_RESOURCE_VIEW_DESC view{};
    view.Format = description.Format;
    view.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    view.Texture2D.MipLevels = static_cast<UINT>(-1);
    ComPtr<ID3D11ShaderResourceView> shader_view;
    if (FAILED(device->CreateShaderResourceView(texture.Get(), &view, &shader_view))) return false;
    context->GenerateMips(shader_view.Get());

    static ComPtr<ID3D11ShaderResourceView> retained;
    retained = shader_view;
    ui::set_brand_texture(reinterpret_cast<ImTextureID>(retained.Get()),
        {static_cast<float>(width), static_cast<float>(height)});
    return true;
}

}

void configure_metrics(std::wstring path) { metrics_path = std::move(path); }
UiFrameStats ui_frame_stats() noexcept { return frame_statistics; }

std::wstring windows_error(DWORD error) {
    wchar_t* message{};
    const auto size = FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
        FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, error, 0,
        reinterpret_cast<LPWSTR>(&message), 0, nullptr);
    if (!size) {
        return L"Windows error " + std::to_wstring(error);
    }
    std::wstring result(message, size);
    LocalFree(message);
    while (!result.empty() && (result.back() == L'\r' || result.back() == L'\n')) {
        result.pop_back();
    }
    return result;
}

std::optional<std::wstring> choose_file(HWND owner, FileDialog purpose) {
    std::array<wchar_t, 32768> path{};
    OPENFILENAMEW dialog{};
    dialog.lStructSize = sizeof(dialog);
    dialog.hwndOwner = owner;
    dialog.lpstrFile = path.data();
    dialog.nMaxFile = static_cast<DWORD>(path.size());
    dialog.Flags = OFN_EXPLORER | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    dialog.lpstrFilter = L"ETW trace files (*.etl)\0*.etl\0All files\0*.*\0\0";
    dialog.lpstrDefExt = L"etl";
    switch (purpose) {
    case FileDialog::open_trace:
        dialog.lpstrFilter = L"TITAN and ETW recordings\0*.titan;*.titan.partial;*.etl\0All files\0*.*\0\0";
        break;
    case FileDialog::export_csv:
        dialog.lpstrFilter = L"CSV files (*.csv)\0*.csv\0\0";
        dialog.lpstrDefExt = L"csv";
        break;
    case FileDialog::open_packet:
        dialog.lpstrFilter = L"Packet captures (*.pcap, *.pcapng)\0*.pcap;*.pcapng\0\0";
        dialog.lpstrDefExt = L"pcap";
        break;
    case FileDialog::save_packet:
        dialog.lpstrFilter = L"Packet capture (*.pcap)\0*.pcap\0\0";
        dialog.lpstrDefExt = L"pcap";
        break;
    case FileDialog::tls_key_log:
        dialog.lpstrFilter = L"Key log files\0*.log;*.txt;*.keys;*.keylog\0All files\0*.*\0\0";
        dialog.lpstrDefExt = nullptr;
        break;
    case FileDialog::record_trace:
        break;
    }
    BOOL accepted{};
    if (purpose == FileDialog::open_trace || purpose == FileDialog::open_packet || purpose == FileDialog::tls_key_log) {
        dialog.Flags |= OFN_FILEMUSTEXIST;
        accepted = GetOpenFileNameW(&dialog);
    } else {
        dialog.Flags |= OFN_OVERWRITEPROMPT;
        accepted = GetSaveFileNameW(&dialog);
    }
    if (accepted) {
        return std::wstring(path.data());
    }
    const auto error = CommDlgExtendedError();
    if (error != 0) {
        const auto message = L"The file dialog failed. Error " + std::to_wstring(error) + L".";
        MessageBoxW(owner, message.c_str(), application_name, MB_ICONERROR);
    }
    return std::nullopt;
}

void set_theme(HWND window, bool dark) {
    dark_theme = dark;
    applied_dpi = ImGui_ImplWin32_GetDpiScaleForHwnd(window);
    ui::apply_theme(applied_dpi, dark, ui::density());
    const BOOL use_dark = dark ? TRUE : FALSE;
    if (FAILED(DwmSetWindowAttribute(window, 20, &use_dark, sizeof(use_dark))))
        DwmSetWindowAttribute(window, 19, &use_dark, sizeof(use_dark));
    const auto surface = ui::colors().background;
    const COLORREF caption = RGB(static_cast<BYTE>(surface.x * 255),
                                static_cast<BYTE>(surface.y * 255), static_cast<BYTE>(surface.z * 255));
    DwmSetWindowAttribute(window, 35, &caption, sizeof(caption));
}

int run_native(HINSTANCE instance, const std::function<void(HWND, ID3D11Device*)>& frame,
               std::chrono::milliseconds smoke_duration) {
    const auto native_begin = Clock::now();
    frame_statistics = {};
    FrameMeasurements measurements;
    ImGui_ImplWin32_EnableDpiAwareness();
    WNDCLASSEXW class_info{};
    class_info.cbSize = sizeof(class_info);
    class_info.lpfnWndProc = window_proc;
    class_info.hInstance = instance;
    class_info.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    class_info.hIcon = LoadIconW(instance, L"TITAN_DASHBOARD_ICON");
    class_info.hIconSm = static_cast<HICON>(LoadImageW(instance, L"TITAN_DASHBOARD_ICON", IMAGE_ICON,
        GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_SHARED));
    class_info.lpszClassName = window_class;
    if (!RegisterClassExW(&class_info)) {
        if (!smoke_duration.count()) {
            MessageBoxW(nullptr, windows_error(GetLastError()).c_str(), application_name, MB_ICONERROR);
        }
        return 1;
    }
    WindowState state;
    int x = CW_USEDEFAULT, y = CW_USEDEFAULT, width = 1472, height = 930;
    POINT cursor{};
    MONITORINFO screen{};
    screen.cbSize = sizeof(screen);
    if (GetCursorPos(&cursor) &&
        GetMonitorInfoW(MonitorFromPoint(cursor, MONITOR_DEFAULTTOPRIMARY), &screen)) {
        const auto available_width = screen.rcWork.right - screen.rcWork.left;
        const auto available_height = screen.rcWork.bottom - screen.rcWork.top;
        width = (std::min)(width, static_cast<int>((std::max)(1L, available_width - 24)));
        height = (std::min)(height, static_cast<int>((std::max)(1L, available_height - 24)));
        x = screen.rcWork.left + (available_width - width) / 2;
        y = screen.rcWork.top + (available_height - height) / 2;
    }
    const auto window = CreateWindowExW(0, window_class, report_viewer_window ? L"TITAN Monitor - Report Viewer" : application_name, WS_OVERLAPPEDWINDOW,
        x, y, width, height, nullptr, nullptr, instance, &state);
    if (!window) {
        if (!smoke_duration.count()) {
            MessageBoxW(nullptr, windows_error(GetLastError()).c_str(), application_name, MB_ICONERROR);
        }
        UnregisterClassW(window_class, instance);
        return 1;
    }
    Renderer renderer;
    auto result = renderer.initialize(window);
    if (FAILED(result)) {
        if (!smoke_duration.count()) {
            MessageBoxW(window, windows_error(static_cast<DWORD>(result)).c_str(), application_name, MB_ICONERROR);
        }
        DestroyWindow(window);
        UnregisterClassW(window_class, instance);
        return 1;
    }

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImPlot::CreateContext();
    auto& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_DockingEnable;
    const auto ini_path = smoke_duration.count() ? std::string{} : settings_path();
    io.IniFilename = ini_path.empty() ? nullptr : ini_path.c_str();
    const auto scale = ImGui_ImplWin32_GetDpiScaleForHwnd(window);
    configure_font(scale);
    set_theme(window, true);
    const bool win32_ready = ImGui_ImplWin32_Init(window);
    const bool dx_ready = win32_ready && ImGui_ImplDX11_Init(renderer.device.Get(), renderer.context.Get());
    result = dx_ready ? S_OK : E_FAIL;
    if (dx_ready) load_brand_texture(renderer.device.Get(), renderer.context.Get());
    ShowWindow(window, SW_SHOWDEFAULT);
    UpdateWindow(window);
    bool done = !dx_ready;
    bool rendered = false;
    const auto begin = Clock::now();
    auto next_inactive_frame = begin;
    auto previous_frame = Clock::time_point{};
    bool occluded{};
    while (!done) {
        MSG message;
        bool interaction{};
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            interaction = interaction || (message.message >= WM_MOUSEFIRST && message.message <= WM_MOUSELAST) ||
                (message.message >= WM_KEYFIRST && message.message <= WM_KEYLAST) || message.message == WM_ACTIVATE;
            TranslateMessage(&message);
            DispatchMessageW(&message);
            done = done || message.message == WM_QUIT;
        }
        if (done || (smoke_duration.count() && Clock::now() - begin > smoke_duration)) {
            break;
        }
        if (state.minimized) {
            ++measurements.minimized_waits;
            MsgWaitForMultipleObjectsEx(0, nullptr, 100, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
            continue;
        }
        if (state.width && state.height) {
            result = renderer.resize(state.width, state.height);
            state.width = state.height = 0;
            if (FAILED(result)) {
                break;
            }
        }
        // Bounded smoke runs must keep exercising the UI while asynchronous
        // report replay finishes, including on hidden/occluded CI desktops.
        if (!smoke_duration.count() && rendered && !IsWindowVisible(window)) {
            ++measurements.hidden_waits;
            MsgWaitForMultipleObjectsEx(0, nullptr, 100, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
            continue;
        }
        if (!smoke_duration.count() && occluded) {
            ++measurements.occlusion_tests;
            result = renderer.swap_chain->Present(0, DXGI_PRESENT_TEST);
            if (result == DXGI_STATUS_OCCLUDED) {
                MsgWaitForMultipleObjectsEx(0, nullptr, 100, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
                continue;
            }
            if (FAILED(result)) break;
            occluded = false;
        }
        const bool inactive = GetForegroundWindow() != window;
        const auto now = Clock::now();
        if (inactive && !interaction && now < next_inactive_frame) {
            const auto delay = std::chrono::duration_cast<std::chrono::milliseconds>(next_inactive_frame - now).count();
            MsgWaitForMultipleObjectsEx(0, nullptr, static_cast<DWORD>((std::max)(1LL, delay)),
                                       QS_ALLINPUT, MWMO_INPUTAVAILABLE);
            continue;
        }
        const auto current_dpi = ImGui_ImplWin32_GetDpiScaleForHwnd(window);
        if (std::abs(current_dpi - applied_dpi) > .01f) {
            ImGui_ImplDX11_InvalidateDeviceObjects();
            ImGui::GetIO().Fonts->Clear();
            configure_font(current_dpi);
            applied_dpi = current_dpi;
            ui::apply_theme(current_dpi, dark_theme, ui::density());
            if (!ImGui_ImplDX11_CreateDeviceObjects()) { result = E_FAIL; break; }
        }
        const auto build_begin = Clock::now();
        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();
        frame(window, renderer.device.Get());
        ImGui::Render();
        renderer.clear();
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        const auto build_end = Clock::now();
        frame_statistics.build_ms = std::chrono::duration<double, std::milli>(build_end - build_begin).count();
        frame_statistics.interval_ms = previous_frame == Clock::time_point{} ? 0. :
            std::chrono::duration<double, std::milli>(build_begin - previous_frame).count();
        frame_statistics.frames_per_second = frame_statistics.interval_ms > 0. ? 1000. / frame_statistics.interval_ms : 0.;
        ++frame_statistics.rendered_frames;
        frame_statistics.available = frame_statistics.rendered_frames > 1;
        previous_frame = build_begin;
        if (!metrics_path.empty()) {
            FrameMeasurements::retain(measurements.build, frame_statistics.build_ms);
            if (frame_statistics.interval_ms > 0.) FrameMeasurements::retain(measurements.interval, frame_statistics.interval_ms);
        }
        if (!rendered) measurements.first_render_ms = std::chrono::duration<double, std::milli>(build_end - native_begin).count();
        if (inactive) ++measurements.inactive_frames;
        result = renderer.swap_chain->Present(1, 0);
        if (FAILED(result)) {
            break;
        }
        rendered = true;
        occluded = result == DXGI_STATUS_OCCLUDED;
        next_inactive_frame = build_begin + std::chrono::milliseconds(66);
    }
    if (!measurements.write() && SUCCEEDED(result)) result = E_FAIL;
    if (dx_ready) {
        ImGui_ImplDX11_Shutdown();
    }
    if (win32_ready) {
        ImGui_ImplWin32_Shutdown();
    }
    ImPlot::DestroyContext();
    ImGui::DestroyContext();
    if (FAILED(result) && !smoke_duration.count()) {
        const auto message = L"The DirectX renderer failed. " + windows_error(static_cast<DWORD>(result));
        MessageBoxW(window, message.c_str(), application_name, MB_ICONERROR);
    }
    if (IsWindow(window)) {
        DestroyWindow(window);
    }
    UnregisterClassW(window_class, instance);
    return FAILED(result) || (smoke_duration.count() && !rendered) ? 1 : 0;
}

}
