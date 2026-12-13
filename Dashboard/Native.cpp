#include "Native.hpp"

#include "Shared/Utf.hpp"

#include <commdlg.h>
#include <d3d11.h>
#include <dwmapi.h>
#include <objbase.h>
#include <shellapi.h>
#include <wrl/client.h>

#include <imgui.h>
#include <imgui_impl_dx11.h>
#include <imgui_impl_win32.h>
#include <implot.h>

#include <array>
#include <algorithm>
#include <filesystem>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

namespace titan::dashboard {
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
constexpr wchar_t application_name[] = L"TITAN Kernel Observatory";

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
    return error ? std::string{} : utf8((folder / L"dashboard.ini").wstring());
}

void apply_style(float scale, bool dark) {
    auto& style = ImGui::GetStyle();
    style = ImGuiStyle{};
    if (dark) ImGui::StyleColorsDark();
    else ImGui::StyleColorsLight();
    auto* colors = style.Colors;
    if (dark) {
    colors[ImGuiCol_Text]              = ImVec4(0.88f, 0.92f, 0.97f, 1.0f);
    colors[ImGuiCol_TextDisabled]      = ImVec4(0.58f, 0.65f, 0.74f, 1.0f);
    colors[ImGuiCol_WindowBg]          = ImVec4(0.062f, 0.080f, 0.113f, 1.0f);
    colors[ImGuiCol_TitleBg]           = ImVec4(0.077f, 0.098f, 0.135f, 1.0f);
    colors[ImGuiCol_TitleBgActive]     = ImVec4(0.091f, 0.126f, 0.170f, 1.0f);
    colors[ImGuiCol_MenuBarBg]         = ImVec4(0.067f, 0.088f, 0.126f, 1.0f);
    colors[ImGuiCol_PopupBg]           = ImVec4(0.088f, 0.110f, 0.15f, 0.99f);
    colors[ImGuiCol_Border]            = ImVec4(0.19f, 0.23f, 0.31f, 1.0f);
    colors[ImGuiCol_FrameBg]           = ImVec4(0.11f, 0.15f, 0.20f, 1.0f);
    colors[ImGuiCol_FrameBgHovered]    = ImVec4(0.15f, 0.21f, 0.27f, 1.0f);
    colors[ImGuiCol_FrameBgActive]     = ImVec4(0.18f, 0.25f, 0.32f, 1.0f);
    colors[ImGuiCol_Button]            = ImVec4(0.12f, 0.19f, 0.25f, 1.0f);
    colors[ImGuiCol_ButtonHovered]     = ImVec4(0.14f, 0.30f, 0.34f, 1.0f);
    colors[ImGuiCol_ButtonActive]      = ImVec4(0.14f, 0.39f, 0.42f, 1.0f);
    colors[ImGuiCol_Header]            = ImVec4(0.13f, 0.19f, 0.25f, 1.0f);
    colors[ImGuiCol_HeaderHovered]     = ImVec4(0.15f, 0.27f, 0.32f, 1.0f);
    colors[ImGuiCol_HeaderActive]      = ImVec4(0.16f, 0.33f, 0.37f, 1.0f);
    colors[ImGuiCol_Tab]               = ImVec4(0.090f, 0.119f, 0.160f, 1.0f);
    colors[ImGuiCol_TabHovered]        = ImVec4(0.14f, 0.28f, 0.32f, 1.0f);
    colors[ImGuiCol_TabSelected]       = ImVec4(0.13f, 0.23f, 0.28f, 1.0f);
    colors[ImGuiCol_TabSelectedOverline] = ImVec4(0.28f, 0.79f, 0.75f, 1.0f);
    colors[ImGuiCol_CheckMark]         = ImVec4(0.31f, 0.85f, 0.78f, 1.0f);
    colors[ImGuiCol_TableHeaderBg]      = ImVec4(0.083f, 0.12f, 0.17f, 1.0f);
    colors[ImGuiCol_TableRowBgAlt]      = ImVec4(0.083f, 0.102f, 0.140f, 1.0f);
    } else {
        colors[ImGuiCol_Text]              = ImVec4(.11f,.17f,.26f,1);
        colors[ImGuiCol_TextDisabled]      = ImVec4(.37f,.43f,.52f,1);
        colors[ImGuiCol_WindowBg]          = ImVec4(.96f,.97f,.99f,1);
        colors[ImGuiCol_ChildBg]           = ImVec4(.99f,.995f,1,1);
        colors[ImGuiCol_PopupBg]           = ImVec4(1,1,1,1);
        colors[ImGuiCol_TitleBg]           = ImVec4(.91f,.93f,.97f,1);
        colors[ImGuiCol_TitleBgActive]     = ImVec4(.87f,.91f,.98f,1);
        colors[ImGuiCol_Border]            = ImVec4(.81f,.86f,.93f,1);
        colors[ImGuiCol_FrameBg]           = ImVec4(1,1,1,1);
        colors[ImGuiCol_FrameBgHovered]    = ImVec4(.89f,.93f,1,1);
        colors[ImGuiCol_FrameBgActive]     = ImVec4(.84f,.90f,.99f,1);
        colors[ImGuiCol_Button]            = ImVec4(.89f,.92f,.98f,1);
        colors[ImGuiCol_ButtonHovered]     = ImVec4(.82f,.89f,1,1);
        colors[ImGuiCol_ButtonActive]      = ImVec4(.77f,.85f,.99f,1);
        colors[ImGuiCol_Header]            = ImVec4(.81f,.88f,1,1);
        colors[ImGuiCol_HeaderHovered]     = ImVec4(.84f,.90f,1,1);
        colors[ImGuiCol_HeaderActive]      = ImVec4(.76f,.85f,1,1);
        colors[ImGuiCol_TableHeaderBg]      = ImVec4(.88f,.92f,.98f,1);
        colors[ImGuiCol_TableRowBgAlt]      = ImVec4(.92f,.94f,.98f,.7f);
    }
    style.WindowPadding = ImVec2(18, 14);
    style.FramePadding = ImVec2(9, 6);
    style.CellPadding = ImVec2(8, 4);
    style.ItemSpacing = ImVec2(8, 8);
    style.FrameRounding = 4;
    style.WindowRounding = 3;
    style.PopupRounding = 4;
    style.TabRounding = 5;
    style.ScaleAllSizes(scale);
    auto& plot = ImPlot::GetStyle();
    if (dark) ImPlot::StyleColorsDark();
    else ImPlot::StyleColorsLight();
    plot.Colors[ImPlotCol_PlotBg] = dark ? ImVec4(.043f,.059f,.084f,1) : ImVec4(1,1,1,1);
    plot.Colors[ImPlotCol_PlotBorder] = colors[ImGuiCol_Border];
    plot.Colors[ImPlotCol_AxisGrid] = dark ? ImVec4(.18f,.24f,.31f,.36f) : ImVec4(.44f,.53f,.67f,.23f);
}

void configure_font(float scale) {
    wchar_t system_path[MAX_PATH]{};
    const auto length = GetWindowsDirectoryW(system_path, ARRAYSIZE(system_path));
    auto& io = ImGui::GetIO();
    if (length && length < ARRAYSIZE(system_path)) {
        const auto font_path = std::filesystem::path(system_path) / L"Fonts" / L"segoeui.ttf";
        std::error_code error;
        if (std::filesystem::is_regular_file(font_path, error)) {
            io.Fonts->AddFontFromFileTTF(utf8(font_path.wstring()).c_str(), 16.0f * scale);
        }
    }
    if (io.Fonts->Fonts.empty()) {
        ImFontConfig configuration;
        configuration.SizePixels = 16.0f * scale;
        io.Fonts->AddFontDefault(&configuration);
    }
}

}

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
        dialog.lpstrFilter = L"TITAN and ETW recordings\0*.titan;*.etl\0All files\0*.*\0\0";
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
    apply_style(ImGui_ImplWin32_GetDpiScaleForHwnd(window), dark);
    const BOOL use_dark = dark ? TRUE : FALSE;
    if (FAILED(DwmSetWindowAttribute(window, 20, &use_dark, sizeof(use_dark))))
        DwmSetWindowAttribute(window, 19, &use_dark, sizeof(use_dark));
    const COLORREF caption = dark ? RGB(16, 20, 29) : RGB(243, 246, 252);
    DwmSetWindowAttribute(window, 35, &caption, sizeof(caption));
}

int run_native(HINSTANCE instance, const std::function<void(HWND, ID3D11Device*)>& frame,
               std::chrono::milliseconds smoke_duration) {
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
    MONITORINFO screen{sizeof(screen)};
    if (GetCursorPos(&cursor) &&
        GetMonitorInfoW(MonitorFromPoint(cursor, MONITOR_DEFAULTTOPRIMARY), &screen)) {
        const auto available_width = screen.rcWork.right - screen.rcWork.left;
        const auto available_height = screen.rcWork.bottom - screen.rcWork.top;
        width = (std::min)(width, static_cast<int>((std::max)(1L, available_width - 24)));
        height = (std::min)(height, static_cast<int>((std::max)(1L, available_height - 24)));
        x = screen.rcWork.left + (available_width - width) / 2;
        y = screen.rcWork.top + (available_height - height) / 2;
    }
    const auto window = CreateWindowExW(0, window_class, application_name, WS_OVERLAPPEDWINDOW,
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
    set_theme(window, false);
    configure_font(scale);
    const bool win32_ready = ImGui_ImplWin32_Init(window);
    const bool dx_ready = win32_ready && ImGui_ImplDX11_Init(renderer.device.Get(), renderer.context.Get());
    result = dx_ready ? S_OK : E_FAIL;
    ShowWindow(window, SW_SHOWDEFAULT);
    UpdateWindow(window);
    bool done = !dx_ready;
    bool rendered = false;
    const auto begin = std::chrono::steady_clock::now();
    while (!done) {
        MSG message;
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
            done = done || message.message == WM_QUIT;
        }
        if (done || (smoke_duration.count() && std::chrono::steady_clock::now() - begin > smoke_duration)) {
            break;
        }
        if (state.minimized) {
            MsgWaitForMultipleObjectsEx(0, nullptr, 50, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
            continue;
        }
        if (state.width && state.height) {
            result = renderer.resize(state.width, state.height);
            state.width = state.height = 0;
            if (FAILED(result)) {
                break;
            }
        }
        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();
        frame(window, renderer.device.Get());
        ImGui::Render();
        renderer.clear();
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        result = renderer.swap_chain->Present(1, 0);
        if (FAILED(result)) {
            break;
        }
        rendered = true;
        if (result == DXGI_STATUS_OCCLUDED) {
            MsgWaitForMultipleObjectsEx(0, nullptr, 50, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        }
    }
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
