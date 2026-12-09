#include "Dashboard/DriverDetails.hpp"
#include "Dashboard/DriverProfileView.hpp"
#include "Dashboard/Native.hpp"
#include "Dashboard/Session.hpp"

#include "Shared/Utf.hpp"

#include <imgui.h>

#include <psapi.h>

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

bool loaded_once(const std::wstring& image) {
    constexpr DWORD bytes = 16384 * sizeof(LPVOID);
    std::vector<LPVOID> bases(bytes / sizeof(LPVOID));
    DWORD needed{};
    if (!K32EnumDeviceDrivers(bases.data(), bytes, &needed) || !needed ||
        needed > bytes || needed % sizeof(LPVOID)) return false;
    std::array<wchar_t, 32768> path{};
    unsigned matches{};
    for (std::size_t index = 0; index < needed / sizeof(LPVOID); ++index) {
        if (!bases[index]) return false;
        const auto count = K32GetDeviceDriverFileNameW(bases[index], path.data(),
                                                      static_cast<DWORD>(path.size()));
        if (!count || count >= path.size()) return false;
        if (same_path(canonical_image(std::wstring(path.data(), count)), image)) {
            if (++matches > 1) return false;
        }
    }
    return matches == 1;
}

struct DriverControlResult {
    std::wstring service;
    std::wstring image;
    std::string message;
};

DriverControlResult driver_error(std::string_view message, DWORD code) {
    std::string result(message);
    result += " ";
    result += utf8(windows_error(code));
    return {{}, {}, std::move(result)};
}

DriverControlResult validate_and_control(const std::string& path, const std::wstring& confirmed_service,
                                         const std::wstring& confirmed_image) {
    auto image = canonical_image(wide(path));
    if (image.empty()) return {{}, {}, "A local driver image path could not be verified."};
    if (!confirmed_image.empty() && !same_path(confirmed_image, image))
        return {{}, {}, "The image path changed after confirmation was requested."};
    if (!loaded_once(image))
        return {{}, {}, "The live driver inventory is restricted or the selected image does not have a unique loaded match."};

    ScHandle manager{OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT | SC_MANAGER_ENUMERATE_SERVICE)};
    if (!manager.value) return driver_error("Could not enumerate driver services.", GetLastError());
    std::vector<BYTE> services(256 * 1024);
    DWORD needed{}, count{}, resume{};
    if (!EnumServicesStatusExW(manager.value, SC_ENUM_PROCESS_INFO, SERVICE_DRIVER, SERVICE_ACTIVE,
            services.data(), static_cast<DWORD>(services.size()), &needed, &count, &resume, nullptr))
        return driver_error("Could not obtain a complete active driver service inventory.", GetLastError());

    std::wstring match;
    const auto* entries = reinterpret_cast<const ENUM_SERVICE_STATUS_PROCESSW*>(services.data());
    std::vector<BYTE> config_bytes(8192);
    for (DWORD index = 0; index < count; ++index) {
        const auto& entry = entries[index];
        ScHandle service{OpenServiceW(manager.value, entry.lpServiceName, SERVICE_QUERY_CONFIG)};
        if (!service.value)
            return driver_error("Could not verify the active driver service inventory.", GetLastError());
        if (!QueryServiceConfigW(service.value, reinterpret_cast<QUERY_SERVICE_CONFIGW*>(config_bytes.data()),
                static_cast<DWORD>(config_bytes.size()), &needed))
            return driver_error("Could not verify an active driver service path.", GetLastError());
        const auto* config = reinterpret_cast<const QUERY_SERVICE_CONFIGW*>(config_bytes.data());
        if (!config->lpBinaryPathName || !same_path(canonical_image(config->lpBinaryPathName), image)) continue;
        if (!match.empty()) return {{}, {}, "Multiple active driver services match this image."};
        match = entry.lpServiceName;
    }
    if (match.empty()) return {{}, {}, "No active driver service matches the full image path."};
    if (!confirmed_service.empty() && !same_path(confirmed_service, match))
        return {{}, {}, "The matching service changed after confirmation was requested."};

    ScHandle service{OpenServiceW(manager.value, match.c_str(),
                                  SERVICE_QUERY_CONFIG | SERVICE_QUERY_STATUS | SERVICE_STOP)};
    if (!service.value) return driver_error("Windows did not grant stop access to this service.", GetLastError());
    auto* config = reinterpret_cast<QUERY_SERVICE_CONFIGW*>(config_bytes.data());
    if (!QueryServiceConfigW(service.value, config, static_cast<DWORD>(config_bytes.size()), &needed))
        return driver_error("Could not recheck the selected service configuration.", GetLastError());
    if (!config->lpBinaryPathName || !same_path(canonical_image(config->lpBinaryPathName), image))
        return {{}, {}, "The service image path changed during verification."};
    if (config->dwServiceType != SERVICE_KERNEL_DRIVER || config->dwStartType != SERVICE_DEMAND_START ||
        config->dwErrorControl == SERVICE_ERROR_SEVERE || config->dwErrorControl == SERVICE_ERROR_CRITICAL ||
        (config->lpLoadOrderGroup && *config->lpLoadOrderGroup) ||
        same_path(match, L"TitanMonitor"))
        return {{}, {}, "This action requires an ungrouped, manual-start kernel driver service."};

    SERVICE_STATUS status{};
    if (!QueryServiceStatus(service.value, &status))
        return driver_error("Could not verify the selected driver status.", GetLastError());
    if (status.dwCurrentState != SERVICE_RUNNING || !(status.dwControlsAccepted & SERVICE_ACCEPT_STOP))
        return {{}, {}, "The service is no longer running or cannot currently accept Stop."};
    if (confirmed_service.empty()) return {std::move(match), std::move(image), {}};

    // SCM rejects a stop when an active dependent service is present.
    if (!ControlService(service.value, SERVICE_CONTROL_STOP, &status))
        return driver_error("Windows rejected the stop request.", GetLastError());
    return {{}, {}, status.dwCurrentState == SERVICE_STOPPED ? "Windows reports the driver service stopped."
                                                              : "Windows accepted the driver service stop request."};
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
        if ((ImGui::Button("Check unload availability") || check_unload) && !operation_.valid()) {
            selected_ = image;
            result_ = {};
            start({});
        }
        ImGui::EndDisabled();
        if (selected_ != image) return;
        if (operation_.valid()) ImGui::TextDisabled("Checking the driver service");
        if (!result_.message.empty()) ImGui::TextWrapped("%s", result_.message.c_str());
        if (result_.service.empty()) return;

        ImGui::SameLine();
        if (ImGui::Button("Unload driver")) ImGui::OpenPopup("Unload driver service");
        if (ImGui::BeginPopupModal("Unload driver service", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
            ImGui::Text("Stop the driver service %s?", utf8(result_.service).c_str());
            ImGui::TextWrapped("%s", image.c_str());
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
                    return validate_and_control(path, confirmed.service, confirmed.image);
                });
        } catch (const std::exception&) {
            result_ = {{}, {}, "Could not start driver service verification."};
        }
    }

    std::future<DriverControlResult> operation_;
    DriverControlResult result_;
    std::string selected_;
};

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
                         bool check_unload) {
    const ImVec4 accent = dark ? ImVec4{.54f, .72f, .98f, 1.f} : ImVec4{.21f, .36f, .65f, 1.f};
    ImGui::PushID(driver.path.c_str());
    const auto basename = driver.path.find_last_of("/\\");
    ImGui::TextColored(accent, "%s", driver.path.c_str() + (basename == std::string::npos ? 0 : basename + 1));
    ImGui::TextWrapped("%s", driver.path.c_str());
    static DriverControlUi control;
    control.draw(driver.path, allow_actions, check_unload);
    auto local = driver_image_path(wide(driver.path));
    if (path_prefix(local, LR"(\Device\HarddiskVolume)") && local.find(L':') == std::wstring::npos)
        local.insert(0, LR"(\\?\GLOBALROOT)");
    else if (local.size() < 3 || local[1] != L':' || local[2] != L'\\' ||
        local.find(L':', 2) != std::wstring::npos)
        local.clear();
    draw_driver_profile(snapshot, driver, local);
    ImGui::PopID();
}

}
