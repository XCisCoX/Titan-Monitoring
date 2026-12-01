#include "Dashboard/DriverDetails.hpp"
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
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace titan::dashboard {
namespace {

constexpr std::size_t evidence_limit = 2048;
constexpr std::size_t event_limit = 64;
constexpr std::size_t hotspot_limit = 10;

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

std::wstring canonical_image(std::wstring path) {
    if (path.size() > 2 && path.front() == L'"' && path.back() == L'"')
        path = path.substr(1, path.size() - 2);
    if (path.find(L'"') != std::wstring::npos || path.empty()) return {};

    constexpr std::wstring_view system_root = LR"(\SystemRoot\)";
    constexpr std::wstring_view system_root_variable = LR"(%SystemRoot%\)";
    const auto root_size = path_prefix(path, system_root) ? system_root.size() :
        (path_prefix(path, system_root_variable) ? system_root_variable.size() : 0);
    if (root_size) {
        std::array<wchar_t, MAX_PATH> windows{};
        const auto count = GetSystemWindowsDirectoryW(windows.data(), static_cast<UINT>(windows.size()));
        if (!count || count >= windows.size()) return {};
        path.replace(0, root_size - 1, windows.data(), count);
    }
    if (path_prefix(path, LR"(\??\)")) path.erase(0, 4);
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
    void draw(const std::string& image, bool allowed) {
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
        if (ImGui::Button("Check unload availability")) {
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

struct Hotspot {
    std::uint32_t image_stamp;
    std::uint64_t relative_address;
    std::uint64_t count;
};

struct Evidence {
    std::vector<Hotspot> hotspots;
    std::array<const Row*, event_limit> events{};
    std::size_t event_count{};
    std::uint64_t samples{};
    std::uint64_t samples_with_offsets{};
};

Evidence examine_retained_rows(const Snapshot& snapshot, const DriverUsage& driver) {
    Evidence result;
    std::map<std::pair<std::uint32_t, std::uint64_t>, std::uint64_t> counts;
    const double window_end = std::floor(snapshot.last);
    const double window_start = window_end - snapshot.driver_window_seconds;
    const auto inspected = std::min(evidence_limit, snapshot.rows.size());
    for (std::size_t index = 0; index < inspected; ++index) {
        const auto& row = snapshot.rows[snapshot.rows.size() - index - 1];
        const auto& event = row.event;
        const bool lifecycle = (event.kind == Kind::image_load || event.kind == Kind::image_unload) &&
            event.pid == 0 && !row.detail_truncated && event.name == driver.path;
        const auto& observation = row.observation;
        if (!lifecycle && observation.module != driver.path) {
            continue;
        }
        if (result.event_count < result.events.size()) {
            result.events[result.event_count++] = &row;
        }
        if (event.kind == Kind::sample && event.seconds >= window_start && event.seconds < window_end) {
            ++result.samples;
            if (observation.module_size && observation.module_rva < observation.module_size) {
                ++counts[{observation.module_stamp, observation.module_rva}];
                ++result.samples_with_offsets;
            }
        }
    }
    result.hotspots.reserve(counts.size());
    for (const auto& [location, count] : counts) {
        result.hotspots.push_back({location.first, location.second, count});
    }
    std::ranges::sort(result.hotspots, [](const Hotspot& left, const Hotspot& right) {
        if (left.count != right.count) return left.count > right.count;
        if (left.image_stamp != right.image_stamp) return left.image_stamp < right.image_stamp;
        return left.relative_address < right.relative_address;
    });
    if (result.hotspots.size() > hotspot_limit) result.hotspots.resize(hotspot_limit);
    return result;
}

void show_hotspots(const Evidence& evidence) {
    ImGui::SeparatorText("CPU sample hotspots");
    if (evidence.hotspots.empty()) {
        ImGui::TextDisabled(evidence.samples ? "Image-relative addresses are unavailable for these samples."
                                            : "No retained samples in the usage window.");
        return;
    }
    ImGui::TextDisabled("%llu samples with image offsets out of %llu inspected driver samples",
        static_cast<unsigned long long>(evidence.samples_with_offsets),
        static_cast<unsigned long long>(evidence.samples));
    if (ImGui::BeginTable("sample-hotspots", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("Image offset");
        ImGui::TableSetupColumn("PE stamp");
        ImGui::TableSetupColumn("Samples");
        ImGui::TableHeadersRow();
        for (const auto& hotspot : evidence.hotspots) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::Text("0x%llX", static_cast<unsigned long long>(hotspot.relative_address));
            ImGui::TableNextColumn();
            if (hotspot.image_stamp) ImGui::Text("%08X", hotspot.image_stamp);
            else ImGui::TextDisabled("Unavailable");
            ImGui::TableNextColumn();
            ImGui::Text("%llu", static_cast<unsigned long long>(hotspot.count));
        }
        ImGui::EndTable();
    }
}

void show_recent_events(const Evidence& evidence, std::size_t retained) {
    ImGui::SeparatorText("Recent attributable events");
    ImGui::TextDisabled("Showing up to %zu matches from %zu retained records", event_limit, retained);
    if (!evidence.event_count) {
        ImGui::TextDisabled("No matching events in the inspected records.");
        return;
    }
    const auto flags = ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_ScrollY;
    if (ImGui::BeginTable("driver-evidence", 5, flags, ImVec2(-1, 200))) {
        ImGui::TableSetupColumn("Event #", 0, 0.8f);
        ImGui::TableSetupColumn("Time (s)", 0, 1.1f);
        ImGui::TableSetupColumn("Activity", 0, 1.45f);
        ImGui::TableSetupColumn("CPU", 0, 0.6f);
        ImGui::TableSetupColumn("Duration", 0, 1.0f);
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableHeadersRow();
        for (std::size_t index = 0; index < evidence.event_count; ++index) {
            const auto& row = *evidence.events[index];
            const auto& event = row.event;
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::Text("%llu", static_cast<unsigned long long>(row.id));
            ImGui::TableNextColumn();
            ImGui::Text("%.6f", event.seconds);
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(kind_name(event.kind));
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", record_quality(event));
            ImGui::TableNextColumn();
            if (event.cpu != unknown_id) ImGui::Text("%u", event.cpu);
            else ImGui::TextDisabled("-");
            ImGui::TableNextColumn();
            if (event.has_duration) ImGui::Text("%.2f us", event.duration_seconds * 1e6);
            else ImGui::TextDisabled("-");
        }
        ImGui::EndTable();
    }
}

}

void draw_driver_details(const Snapshot& snapshot, const DriverUsage& driver, bool dark, bool allow_actions) {
    const ImVec4 accent = dark ? ImVec4{.54f, .72f, .98f, 1.f} : ImVec4{.21f, .36f, .65f, 1.f};
    ImGui::PushID(driver.path.c_str());
    const auto basename = driver.path.find_last_of("/\\");
    ImGui::TextColored(accent, "%s", driver.path.c_str() + (basename == std::string::npos ? 0 : basename + 1));
    ImGui::TextWrapped("%s", driver.path.c_str());
    if (snapshot.samples_in_driver_window) {
        const double share = 100. * static_cast<double>(driver.samples) /
            static_cast<double>(snapshot.samples_in_driver_window);
        ImGui::Text("Sampled CPU share %.2f%% · %llu samples · %.0f s",
            share, static_cast<unsigned long long>(driver.samples), snapshot.driver_window_seconds);
    } else {
        ImGui::TextDisabled("Sampled CPU share unavailable");
    }
    if (snapshot.driver_window_seconds > 0. && snapshot.interrupt_coverage) {
        if (driver.dpc_seconds > 0.) ImGui::Text("Attributed DPC %.3f ms", driver.dpc_seconds * 1000.);
        else ImGui::TextDisabled("No attributed DPC duration in the usage window");
        if (driver.isr_seconds > 0.) ImGui::Text("Attributed ISR %.3f ms", driver.isr_seconds * 1000.);
        else ImGui::TextDisabled("No attributed ISR duration in the usage window");
    } else {
        ImGui::TextDisabled("DPC and ISR durations unavailable");
    }
    if (snapshot.trace.events_lost || snapshot.trace.buffers_lost || snapshot.trace.live_delivery_lost)
        ImGui::TextDisabled("Capture reported loss. The available measurements are partial.");

    static DriverControlUi control;
    control.draw(driver.path, allow_actions);
    const auto evidence = examine_retained_rows(snapshot, driver);
    show_hotspots(evidence);
    show_recent_events(evidence, std::min(evidence_limit, snapshot.rows.size()));
    ImGui::PopID();
}

}
