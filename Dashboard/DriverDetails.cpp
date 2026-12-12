#include "Dashboard/DriverDetails.hpp"
#include "Dashboard/DriverProfileView.hpp"
#include "Dashboard/Native.hpp"
#include "Dashboard/Session.hpp"

#include "Shared/Utf.hpp"

#include <imgui.h>

#include <objbase.h>
#include <shellapi.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <future>
#include <filesystem>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include <cstdio>

namespace titan::dashboard {
namespace {

struct ScHandle {
    SC_HANDLE value;
    ~ScHandle() { if (value) CloseServiceHandle(value); }
};

struct FileHandle {
    HANDLE value;
    ~FileHandle() { if (value != INVALID_HANDLE_VALUE) CloseHandle(value); }
};

bool same_path(std::wstring_view first, std::wstring_view second) {
    return first.size() == second.size() && !first.empty() &&
        CompareStringOrdinal(first.data(), static_cast<int>(first.size()), second.data(),
                             static_cast<int>(second.size()), TRUE) == CSTR_EQUAL;
}

bool path_prefix(std::wstring_view path, std::wstring_view prefix) {
    return path.size() >= prefix.size() && same_path(path.substr(0, prefix.size()), prefix);
}

std::wstring wide(std::string_view text) {
    if (text.empty() || text.size() >= 32768 || text.find('\0') != std::string_view::npos) return {};
    const auto length = static_cast<int>(text.size());
    const int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), length, nullptr, 0);
    if (count <= 0) return {};
    std::wstring result(static_cast<std::size_t>(count), L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), length, result.data(), count);
    return result;
}

std::wstring driver_image_path(std::wstring path) {
    if (path.size() > 2 && path.front() == L'"' && path.back() == L'"')
        path = path.substr(1, path.size() - 2);
    if (path.find(L'"') != std::wstring::npos || path.empty()) return {};

    constexpr std::wstring_view system_root = LR"(\SystemRoot\)";
    constexpr std::wstring_view system_root_variable = LR"(%SystemRoot%\)";
    const auto root_size = path_prefix(path, system_root) ? system_root.size() :
        (path_prefix(path, system_root_variable) ? system_root_variable.size() : 0);
    const bool relative = path_prefix(path, LR"(System32\)");
    if (root_size || relative) {
        std::array<wchar_t, MAX_PATH> windows{};
        const auto count = GetSystemWindowsDirectoryW(windows.data(), static_cast<UINT>(windows.size()));
        if (!count || count >= windows.size()) return {};
        if (relative) path.insert(0, 1, L'\\');
        path.replace(0, relative ? 0 : root_size - 1, windows.data(), count);
    }
    if (path_prefix(path, LR"(\??\)")) path.erase(0, 4);
    return path;
}

std::wstring canonical_image(std::wstring path) {
    path = driver_image_path(std::move(path));
    if (path.size() < 4 || !same_path(std::wstring_view(path).substr(path.size() - 4), L".sys"))
        return {};
    if (path_prefix(path, LR"(\Device\HarddiskVolume)")) {
        if (path.find(L':') != std::wstring::npos) return {};
        path.insert(0, LR"(\\?\GLOBALROOT)");
    } else {
        const bool drive = path[1] == L':' && path[2] == L'\\' &&
            ((path[0] >= L'A' && path[0] <= L'Z') || (path[0] >= L'a' && path[0] <= L'z'));
        if (!drive || path.find(L':', 2) != std::wstring::npos) return {};
    }

    FileHandle file{CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr)};
    if (file.value == INVALID_HANDLE_VALUE) return {};
    constexpr auto flags = FILE_NAME_NORMALIZED | VOLUME_NAME_NT;
    std::wstring result(MAX_PATH, L'\0');
    auto count = GetFinalPathNameByHandleW(file.value, result.data(), static_cast<DWORD>(result.size()), flags);
    if (count >= result.size() && count <= 32768) {
        result.resize(count);
        count = GetFinalPathNameByHandleW(file.value, result.data(), static_cast<DWORD>(result.size()), flags);
    }
    if (!count || count >= result.size()) return {};
    result.resize(count);
    return path_prefix(result, LR"(\Device\HarddiskVolume)") ? result : std::wstring{};
}

struct DriverControlResult {
    std::wstring service;
    std::wstring image;
    std::string message;
    DWORD error{};
    bool elevation{};
};

DriverControlResult driver_error(std::string_view message, DWORD code) {
    std::string result(message);
    result += " ";
    result += utf8(windows_error(code));
    return {{}, {}, std::move(result), code};
}

DriverControlResult validate_and_control(const std::string& path, const std::wstring& confirmed_service,
                                         const std::wstring& confirmed_image) {
    auto image = canonical_image(wide(path));
    if (image.empty()) return {{}, {}, "A local driver image could not be verified.", ERROR_INVALID_NAME};
    if (!confirmed_image.empty() && !same_path(confirmed_image, image))
        return {{}, {}, "The image path changed after confirmation was requested.", ERROR_INVALID_DATA};

    ScHandle manager{OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT | SC_MANAGER_ENUMERATE_SERVICE)};
    if (!manager.value) return driver_error("Could not enumerate driver services.", GetLastError());
    std::vector<BYTE> services(256 * 1024);
    DWORD needed{}, count{}, resume{};
    std::wstring match;
    std::vector<BYTE> config_bytes(8192);
    do {
        const auto previous = resume;
        if (!EnumServicesStatusExW(manager.value, SC_ENUM_PROCESS_INFO, SERVICE_DRIVER, SERVICE_ACTIVE,
                services.data(), static_cast<DWORD>(services.size()), &needed, &count, &resume, nullptr) &&
            (GetLastError() != ERROR_MORE_DATA || !count || resume == previous))
            return driver_error("Could not enumerate active driver services.", GetLastError());
        const auto* entries = reinterpret_cast<const ENUM_SERVICE_STATUS_PROCESSW*>(services.data());
        for (DWORD index = 0; index < count; ++index) {
            const auto& entry = entries[index];
            ScHandle service{OpenServiceW(manager.value, entry.lpServiceName, SERVICE_QUERY_CONFIG)};
            if (!service.value) continue;
            auto* config = reinterpret_cast<QUERY_SERVICE_CONFIGW*>(config_bytes.data());
            if (!QueryServiceConfigW(service.value, config, static_cast<DWORD>(config_bytes.size()), &needed) ||
                !config->lpBinaryPathName || !same_path(canonical_image(config->lpBinaryPathName), image)) continue;
            if (!match.empty()) return {{}, {}, "Multiple active driver services use this image.", ERROR_DUP_NAME};
            match = entry.lpServiceName;
        }
    } while (resume);
    if (match.empty())
        return {{}, {}, "No accessible, active driver service matches this image path.", ERROR_NOT_FOUND};
    if (!confirmed_service.empty() && !same_path(confirmed_service, match))
        return {{}, {}, "The matching driver service changed after confirmation.", ERROR_INVALID_DATA};

    ScHandle service{OpenServiceW(manager.value, match.c_str(),
                                  SERVICE_QUERY_CONFIG | SERVICE_QUERY_STATUS)};
    if (!service.value) return driver_error("Could not verify the selected driver service.", GetLastError());
    auto* config = reinterpret_cast<QUERY_SERVICE_CONFIGW*>(config_bytes.data());
    if (!QueryServiceConfigW(service.value, config, static_cast<DWORD>(config_bytes.size()), &needed))
        return driver_error("Could not recheck the selected service configuration.", GetLastError());
    if (!config->lpBinaryPathName || !same_path(canonical_image(config->lpBinaryPathName), image))
        return {{}, {}, "The service image path changed during verification.", ERROR_INVALID_DATA};
    if (same_path(match, L"TitanMonitor"))
        return {{}, {}, "TitanMonitor is the active collector driver. Use TITAN Setup to remove it.", ERROR_ACCESS_DENIED};
    if (config->dwStartType == SERVICE_BOOT_START || config->dwStartType == SERVICE_SYSTEM_START ||
        config->dwErrorControl >= SERVICE_ERROR_SEVERE)
        return {{}, {}, "Boot, system-start and critical drivers require Windows servicing.", ERROR_ACCESS_DENIED};
    if (config->dwServiceType != SERVICE_KERNEL_DRIVER)
        return {{}, {}, "This action is available for kernel driver services. File-system filters use Filter Manager.",
            ERROR_INVALID_SERVICE_CONTROL};

    SERVICE_STATUS status{};
    if (!QueryServiceStatus(service.value, &status))
        return driver_error("Could not verify the selected driver status.", GetLastError());
    if (status.dwCurrentState != SERVICE_RUNNING)
        return {{}, {}, "The driver service is no longer running.", ERROR_SERVICE_NOT_ACTIVE};
    if (!(status.dwControlsAccepted & SERVICE_ACCEPT_STOP))
        return {{}, {}, "Windows reports that this driver cannot currently accept Stop.", ERROR_INVALID_SERVICE_CONTROL};
    ScHandle stop{OpenServiceW(manager.value, match.c_str(), SERVICE_QUERY_CONFIG | SERVICE_QUERY_STATUS | SERVICE_STOP)};
    if (!stop.value) {
        const auto error = GetLastError();
        if (error == ERROR_ACCESS_DENIED && confirmed_service.empty()) return {std::move(match), std::move(image), {}, 0, true};
        return driver_error("Windows denied access to stop the selected driver.", error);
    }
    if (confirmed_service.empty()) return {std::move(match), std::move(image), {}};
    if (!QueryServiceConfigW(stop.value, config, static_cast<DWORD>(config_bytes.size()), &needed))
        return driver_error("Could not recheck the selected driver.", GetLastError());
    if (!config->lpBinaryPathName || !same_path(canonical_image(config->lpBinaryPathName), image) ||
        config->dwServiceType != SERVICE_KERNEL_DRIVER || config->dwStartType <= SERVICE_SYSTEM_START ||
        config->dwErrorControl >= SERVICE_ERROR_SEVERE)
        return {{}, {}, "The driver configuration changed before the stop request.", ERROR_INVALID_DATA};

    if (!ControlService(stop.value, SERVICE_CONTROL_STOP, &status))
        return driver_error("Windows rejected the driver stop request.", GetLastError());
    const auto deadline = GetTickCount64() + 15000;
    while (status.dwCurrentState == SERVICE_STOP_PENDING && GetTickCount64() < deadline) {
        Sleep(100);
        if (!QueryServiceStatus(stop.value, &status)) return driver_error("Could not check the stop status.", GetLastError());
    }
    if (status.dwCurrentState == SERVICE_STOPPED) return {{}, {}, "Windows reports the driver service stopped."};
    return {{}, {}, "The driver has not stopped. Check for active devices or dependencies.", ERROR_TIMEOUT};
}

DriverControlResult elevated_stop(const DriverControlResult& confirmed) {
    if (confirmed.image.find(L'"') != std::wstring::npos ||
        confirmed.service.find_first_of(L"\"\\/") != std::wstring::npos)
        return driver_error("Invalid driver identity.", ERROR_INVALID_NAME);
    std::wstring exe(32768, L'\0');
    const auto length = GetModuleFileNameW(nullptr, exe.data(), static_cast<DWORD>(exe.size()));
    if (!length || length >= exe.size()) return driver_error("Could not find TITAN.", ERROR_BAD_PATHNAME);
    exe.resize(length);
    const auto args = L"--stop-driver-service \"" + confirmed.image + L"\" \"" + confirmed.service + L"\"";
    SHELLEXECUTEINFOW request{};
    request.cbSize = sizeof(request);
    request.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
    request.lpVerb = L"runas";
    request.lpFile = exe.c_str();
    request.lpParameters = args.c_str();
    request.nShow = SW_HIDE;
    if (!ShellExecuteExW(&request)) return driver_error("Administrator approval did not complete.", GetLastError());
    if (!request.hProcess) return driver_error("Windows returned no stop process.", ERROR_INVALID_HANDLE);
    DWORD code{};
    const auto wait = WaitForSingleObject(request.hProcess, 30000);
    if (wait == WAIT_OBJECT_0 && !GetExitCodeProcess(request.hProcess, &code)) code = GetLastError();
    CloseHandle(request.hProcess);
    if (wait != WAIT_OBJECT_0) return driver_error("The elevated driver stop did not finish in time.", ERROR_TIMEOUT);
    if (code) return driver_error("Windows could not stop the driver.", code);
    return {{}, {}, "Windows reports the driver service stopped."};
}

class DriverControlUi {
public:
    void draw(const std::string& image, bool allowed, bool check_unload) {
        if (operation_.valid() && operation_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            try {
                result_ = operation_.get();
            } catch (const std::exception&) {
                result_ = {{}, {}, "Driver service verification could not complete."};
            }
        }
        if (!allowed) {
            if (ImGui::BeginPopupModal("Unload driver service")) {
                ImGui::CloseCurrentPopup();
                ImGui::EndPopup();
            }
            return;
        }
        ImGui::BeginDisabled(operation_.valid());
        if ((ImGui::Button("Check stop access") || check_unload) && !operation_.valid()) {
            selected_ = image;
            open_when_ready_ = check_unload;
            result_ = {};
            start({});
        }
        ImGui::EndDisabled();
        if (selected_ != image) return;
        if (operation_.valid()) ImGui::TextDisabled("Checking the driver service");
        if (!result_.message.empty()) ImGui::TextWrapped("%s", result_.message.c_str());
        if (result_.service.empty()) return;

        ImGui::SameLine();
        const auto open = std::exchange(open_when_ready_, false);
        if (ImGui::Button(result_.elevation ? "Stop as administrator…" : "Stop driver…") || open)
            ImGui::OpenPopup("Unload driver service");
        if (ImGui::BeginPopupModal("Unload driver service", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
            ImGui::Text("Stop the driver service %s?", utf8(result_.service).c_str());
            ImGui::TextWrapped("%s", image.c_str());
            ImGui::TextWrapped("Stopping the driver can interrupt devices or applications that use it.");
            if (ImGui::Button("Stop service")) {
                auto confirmed = std::move(result_);
                result_ = {};
                start(std::move(confirmed));
                ImGui::CloseCurrentPopup();
            }
            ImGui::SameLine();
            if (ImGui::Button("Cancel")) ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
        }
    }

private:
    void start(DriverControlResult confirmed) {
        try {
            operation_ = std::async(std::launch::async,
                [path = selected_, confirmed = std::move(confirmed)] {
                    if (confirmed.elevation) {
                        const auto initialized = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
                        const auto result = elevated_stop(confirmed);
                        if (SUCCEEDED(initialized)) CoUninitialize();
                        return result;
                    }
                    return validate_and_control(path, confirmed.service, confirmed.image);
                });
        } catch (const std::exception&) {
            result_ = {{}, {}, "Could not start driver service verification."};
        }
    }

    std::future<DriverControlResult> operation_;
    DriverControlResult result_;
    std::string selected_;
    bool open_when_ready_{};
};

}

DWORD request_driver_stop(const std::wstring& image, const std::wstring& service) {
    if (image.empty() || service.empty()) return ERROR_INVALID_PARAMETER;
    return validate_and_control(utf8(image), service, image).error;
}

bool same_driver_image(std::string_view first, std::string_view second) {
    return same_path(driver_image_path(wide(first)), driver_image_path(wide(second)));
}

std::vector<DriverUsage> running_driver_services() {
    ScHandle manager{OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT | SC_MANAGER_ENUMERATE_SERVICE)};
    if (!manager.value) return {};
    std::vector<BYTE> services(256 * 1024);
    std::vector<BYTE> config_bytes(8192);
    std::map<std::wstring, DriverUsage> paths;
    DWORD resume{};
    do {
        DWORD needed{}, count{};
        const auto previous_resume = resume;
        if (!EnumServicesStatusExW(manager.value, SC_ENUM_PROCESS_INFO, SERVICE_DRIVER, SERVICE_ACTIVE,
                services.data(), static_cast<DWORD>(services.size()), &needed, &count, &resume, nullptr) &&
            (GetLastError() != ERROR_MORE_DATA || !count || resume == previous_resume)) return {};
        const auto* entries = reinterpret_cast<const ENUM_SERVICE_STATUS_PROCESSW*>(services.data());
        for (DWORD i = 0; i < count; ++i) {
            const auto& entry = entries[i];
            if (entry.ServiceStatusProcess.dwCurrentState != SERVICE_RUNNING) continue;
            ScHandle service{OpenServiceW(manager.value, entry.lpServiceName, SERVICE_QUERY_CONFIG)};
            if (!service.value) continue;
            auto* config = reinterpret_cast<QUERY_SERVICE_CONFIGW*>(config_bytes.data());
            if (!QueryServiceConfigW(service.value, config, static_cast<DWORD>(config_bytes.size()), &needed) ||
                !config->lpBinaryPathName) continue;
            auto path = driver_image_path(config->lpBinaryPathName);
            if (path.empty()) continue;
            auto& item = paths[path];
            item.path = utf8(path);
            if (!item.service_name.empty()) item.service_name += ", ";
            item.service_name += utf8(entry.lpServiceName);
            item.service_display = utf8(entry.lpDisplayName);
            item.service_type = config->dwServiceType;
            item.start_type = config->dwStartType;
            if (config->lpDependencies) {
                for (auto dependency = config->lpDependencies; *dependency;
                     dependency += std::char_traits<wchar_t>::length(dependency) + 1) {
                    if (!item.service_dependencies.empty()) item.service_dependencies += ", ";
                    item.service_dependencies += utf8(dependency);
                }
            }
        }
    } while (resume);

    std::vector<DriverUsage> drivers;
    drivers.reserve(paths.size());
    for (auto& [path, driver] : paths) drivers.push_back(std::move(driver));
    return drivers;
}

void draw_driver_details(const Snapshot& snapshot, const DriverUsage& driver, bool dark, bool allow_actions,
                         bool check_unload, std::span<const DriverUsage> services) {
    const ImVec4 accent = dark ? ImVec4{.54f, .72f, .98f, 1.f} : ImVec4{.21f, .36f, .65f, 1.f};
    ImGui::PushID(driver.path.c_str());
    const auto basename = driver.path.find_last_of("/\\");
    ImGui::SetWindowFontScale(1.45f);
    ImGui::TextColored(accent, "%s", driver.path.c_str() + (basename == std::string::npos ? 0 : basename + 1));
    ImGui::SetWindowFontScale(1.f);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", driver.path.c_str());
    static DriverControlUi control;
    control.draw(driver.path, allow_actions, check_unload);
    auto local = driver_image_path(wide(driver.path));
    const DriverUsage* service = driver.service_name.empty() ? nullptr : &driver;
    if (!service && !local.empty()) {
        const auto found = std::ranges::find_if(services, [&](const auto& candidate) {
            return same_path(local, wide(candidate.path));
        });
        if (found != services.end()) service = &*found;
    }
    if (path_prefix(local, LR"(\Device\HarddiskVolume)") && local.find(L':') == std::wstring::npos)
        local.insert(0, LR"(\\?\GLOBALROOT)");
    else if (local.size() < 3 || local[1] != L':' || local[2] != L'\\' ||
        GetDriveTypeW(local.substr(0, 3).c_str()) != DRIVE_FIXED ||
        local.find(L':', 2) != std::wstring::npos)
        local.clear();
    draw_driver_profile(snapshot, driver, local, service);
    ImGui::PopID();
}

}
