#include "Dashboard/Performance.hpp"
#include "Dashboard/NetworkActivity.hpp"
#include "Dashboard/ProcessActions.hpp"
#include "Dashboard/DriverProcess.hpp"
#include "Dashboard/ExecutionActions.hpp"
#include "Dashboard/Native.hpp"
#include "Dashboard/ProcessIcons.hpp"
#include "Dashboard/Session.hpp"
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <iphlpapi.h>
#include <pdh.h>
#include <psapi.h>
#include <shellapi.h>
#include <tlhelp32.h>
#include <wbemidl.h>
#include <wrl/client.h>

#include "Shared/Utf.hpp"
#include <imgui.h>
#include <imgui_internal.h>
#include <implot.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <future>
#include <limits>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace titan::dashboard {
namespace {
using Clock = std::chrono::steady_clock;
constexpr double missing = std::numeric_limits<double>::quiet_NaN();
constexpr double mib = 1024.0 * 1024.0, gib = 1024.0 * mib;
constexpr unsigned history_limit = 61;
constexpr std::size_t watch_limit = 12;
constexpr int network_column = 7;

struct Metric {
    double primary{missing}, secondary{missing};
};
struct ProcessReadings {
    DWORD threads{};
    double cpu{missing}, memory{missing}, io{missing}, rx{missing}, tx{missing};
    double disk_read{missing}, disk_write{missing};
};
struct App : ProcessReadings {
    explicit App(const DriverProcess& entry)
        : name(utf8(entry.name)), path(entry.path), pid(entry.pid), parent_pid(entry.parent_pid),
          creation(entry.creation) {
        threads = entry.thread_count;
    }

    std::string name;
    std::wstring path;
    DWORD pid{}, parent_pid{};
    std::uint64_t creation{};
    std::int64_t first_observed{};
    const char* role{};
    ProcessIdentity group_root;
    ProcessIdentity identity() const { return {pid, creation}; }
};
struct BrowserImage {
    const char* image;
    const char* name;
};
const BrowserImage* browser_image(const std::string& image) {
    static constexpr BrowserImage images[] = {
        {"msedge.exe", "Microsoft Edge"}, {"chrome.exe", "Google Chrome"}, {"brave.exe", "Brave"},
        {"vivaldi.exe", "Vivaldi"}, {"opera.exe", "Opera"}, {"chromium.exe", "Chromium"},
    };
    const auto found = std::ranges::find_if(images, [&](const auto& entry) {
        return _stricmp(image.c_str(), entry.image) == 0;
    });
    return found == std::end(images) ? nullptr : found;
}

bool same_installation(std::wstring_view parent, std::wstring_view child) {
    if (parent.empty() || child.empty()) return false;
    const auto equal = [](std::wstring_view first, std::wstring_view second) {
        return first.size() == second.size() && CompareStringOrdinal(first.data(), static_cast<int>(first.size()),
            second.data(), static_cast<int>(second.size()), TRUE) == CSTR_EQUAL;
    };
    if (equal(parent, child)) return true;
    const auto directory = parent.substr(0, parent.find_last_of(L"\\/"));
    if (directory.size() <= 3 || !equal(directory, child.substr(0, child.find_last_of(L"\\/")))) return false;
    static const auto windows = [] {
        wchar_t path[MAX_PATH]{};
        const auto size = GetSystemWindowsDirectoryW(path, MAX_PATH);
        return size && size < MAX_PATH ? std::wstring(path, size) : std::wstring{};
    }();
    return !windows.empty() && !equal(directory, windows) &&
        !(directory.size() > windows.size() && directory[windows.size()] == L'\\' &&
          equal(directory.substr(0, windows.size()), windows));
}
struct ProcessPoint {
    double seconds, cpu, memory, io{missing}, rx{missing}, tx{missing};
    double disk_read{missing}, disk_write{missing}, read_iops{missing}, write_iops{missing};
};
struct ThreadSample {
    DWORD tid{};
    std::uint64_t creation{}, kernel{}, user{}, cycles{};
    LONG base_priority{};
    std::string name;
    double cpu{missing};
    bool cycles_known{};
};
struct WatchTarget {
    ProcessIdentity identity;
    bool group{};
    bool operator==(const WatchTarget&) const = default;
};
struct WatchRequest {
    WatchTarget target;
    std::int64_t start{};
};
struct ProcessHistory {
    WatchTarget target;
    std::deque<ProcessPoint> points;
    bool visible{};
};
struct Sample {
    double seconds{};
    std::array<Metric, 4> metrics;
    double ram_total{missing};
};
struct PerformanceSnapshot {
    std::deque<Sample> samples;
    std::vector<App> apps;
    std::vector<ProcessHistory> watched;
    ProcessHistory detail;
    std::vector<ThreadSample> threads;
    DWORD thread_error{};
    unsigned cores{};
    bool process_snapshot{};
};

struct ProcessGroup {
    const App* root;
    std::vector<const App*> members;
    std::vector<const App*> visible_members;
    ProcessReadings totals;
};
struct ProcessRow {
    const ProcessGroup* group{};
    const App* app{};
};

const char* process_label(const App& app) {
    return app.role && *app.role ? app.role : app.name.c_str();
}

const char* group_label(const App& app) {
    const auto* browser = browser_image(app.name);
    if (browser) return browser->name;
    return _stricmp(app.name.c_str(), "firefox.exe") == 0 ? "Mozilla Firefox" : app.name.c_str();
}

void identify_process_groups(std::vector<App>& apps) {
    std::unordered_map<DWORD, const App*> processes;
    processes.reserve(apps.size());
    for (const auto& app : apps) processes.emplace(app.pid, &app);
    for (auto& app : apps) {
        const App* root = &app;
        // A reused PID is newer than its predecessor's children.
        for (auto parent = processes.find(root->parent_pid);
             parent != processes.end() && parent->second->creation && parent->second->creation < root->creation &&
                 same_installation(parent->second->path, root->path);
             parent = processes.find(root->parent_pid))
            root = parent->second;
        app.group_root = root->identity();
    }
}

void add_reading(double& total, double value) {
    if (std::isfinite(value)) total = std::isfinite(total) ? total + value : value;
}

void add_readings(ProcessReadings& total, const ProcessReadings& row) {
    total.threads += row.threads;
    constexpr double ProcessReadings::* metrics[] = {&ProcessReadings::cpu, &ProcessReadings::memory,
        &ProcessReadings::io, &ProcessReadings::rx, &ProcessReadings::tx,
        &ProcessReadings::disk_read, &ProcessReadings::disk_write};
    for (const auto metric : metrics) add_reading(total.*metric, row.*metric);
}

double process_metric(const ProcessReadings& row, DWORD pid, int column) {
    switch (column) {
    case 2: return row.cpu;
    case 3: return row.memory;
    case 5: return static_cast<double>(row.threads);
    case 6: return row.io;
    case network_column: return row.rx + row.tx;
    default: return static_cast<double>(pid);
    }
}

bool process_less(const ProcessReadings& left, const App& left_app, const char* left_name,
                  const ProcessReadings& right, const App& right_app, const char* right_name,
                  int column, bool ascending) {
    if (column == 1) {
        const int cmp = _stricmp(left_name, right_name);
        if (cmp != 0) return ascending ? cmp < 0 : cmp > 0;
    } else {
        const auto a = process_metric(left, left_app.pid, column), b = process_metric(right, right_app.pid, column);
        if (std::isfinite(a) != std::isfinite(b)) return std::isfinite(a);
        if (std::isfinite(a) && a != b) return ascending ? a < b : a > b;
    }
    return left_app.pid < right_app.pid;
}

std::string lower_process_text(std::string text) {
    for (auto& ch : text) if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
    return text;
}

struct Timing {
    std::uint64_t creation, time;
    std::uint64_t read{}, write{};
    bool io_known{};
    std::wstring path;
    std::int64_t first_observed{};
    const char* role{};
};
struct Network {
    std::uint64_t incoming, outgoing;
};

double read_counter(PDH_HCOUNTER counter) {
    PDH_FMT_COUNTERVALUE value{};
    if (!counter || PdhGetFormattedCounterValue(counter, PDH_FMT_DOUBLE, nullptr, &value) != ERROR_SUCCESS ||
        value.CStatus > 1 || !std::isfinite(value.doubleValue) || value.doubleValue < 0) return missing;
    return value.doubleValue;
}

class SystemCounters {
public:
    SystemCounters() {
        if (PdhOpenQueryW(nullptr, 0, &query_) != ERROR_SUCCESS) return;
        PdhAddEnglishCounterW(query_, L"\\Processor Information(_Total)\\% Processor Time", 0, &cpu_);
        PdhAddEnglishCounterW(query_, L"\\PhysicalDisk(_Total)\\Disk Read Bytes/sec", 0, &read_);
        PdhAddEnglishCounterW(query_, L"\\PhysicalDisk(_Total)\\Disk Write Bytes/sec", 0, &write_);
    }

    ~SystemCounters() { if (query_) PdhCloseQuery(query_); }

    Sample sample(double seconds, double interval) {
        Sample sample;
        sample.seconds = seconds;
        if (query_ && PdhCollectQueryData(query_) == ERROR_SUCCESS) {
            sample.metrics[0].primary = read_counter(cpu_);
            sample.metrics[2] = {read_counter(read_) / mib, read_counter(write_) / mib};
        }
        MEMORYSTATUSEX memory{};
        memory.dwLength = sizeof(memory);
        if (GlobalMemoryStatusEx(&memory) && memory.ullAvailPhys <= memory.ullTotalPhys) {
            sample.ram_total = memory.ullTotalPhys / gib;
            sample.metrics[1].primary = (memory.ullTotalPhys - memory.ullAvailPhys) / gib;
        }
        sample.metrics[3] = network(interval);
        return sample;
    }

private:
    Metric network(double interval) {
        PMIB_IF_TABLE2 table{};
        if (GetIfTable2(&table) != NO_ERROR) {
            network_.clear();
            return {};
        }
        struct Release {
            PMIB_IF_TABLE2 value;
            ~Release() { FreeMibTable(value); }
        } release{table};
        std::unordered_map<std::uint64_t, Network> next;
        double incoming = 0, outgoing = 0;
        std::size_t matched = 0;
        for (ULONG i = 0; i < table->NumEntries; ++i) {
            const auto& row = table->Table[i];
            if (row.OperStatus != IfOperStatusUp || row.Type == IF_TYPE_SOFTWARE_LOOPBACK ||
                row.Type == IF_TYPE_TUNNEL || !row.InterfaceAndOperStatusFlags.HardwareInterface) continue;
            const auto id = row.InterfaceLuid.Value;
            next.emplace(id, Network{row.InOctets, row.OutOctets});
            const auto old = network_.find(id);
            if (old == network_.end() || row.InOctets < old->second.incoming ||
                row.OutOctets < old->second.outgoing) continue;
            incoming += static_cast<double>(row.InOctets - old->second.incoming);
            outgoing += static_cast<double>(row.OutOctets - old->second.outgoing);
            ++matched;
        }
        const bool same_interfaces = next.size() == network_.size() &&
            std::ranges::all_of(next, [&](const auto& entry) { return network_.contains(entry.first); });
        network_ = std::move(next);
        if (!matched || matched != network_.size() || !same_interfaces || interval <= 0) return {};
        return {incoming * 8 / (interval * 1'000'000.), outgoing * 8 / (interval * 1'000'000.)};
    }

    PDH_HQUERY query_{};
    PDH_HCOUNTER cpu_{}, read_{}, write_{};
    std::unordered_map<std::uint64_t, Network> network_;
};

bool process_activity(PerformanceSnapshot& snapshot, std::unordered_map<DWORD, Timing>& prior, double interval) {
    std::vector<DriverProcess> processes;
    DWORD error{};
    if (!read_process_snapshot(processes, error)) {
        prior.clear();
        return false;
    }

    LARGE_INTEGER observed{};
    QueryPerformanceCounter(&observed);
    std::unordered_map<DWORD, Timing> next;
    next.reserve(processes.size());
    snapshot.apps.reserve(processes.size());
    for (const auto& entry : processes) {
        if (entry.pid == 0) continue;
        App app(entry);
        Timing current{entry.creation, entry.kernel_time + entry.user_time};
        current.read = entry.read_bytes;
        current.write = entry.write_bytes;
        current.io_known = true;
        current.path = entry.path;

        const auto old = prior.find(app.pid);
        if (old != prior.end() && old->second.creation == current.creation) {
            current.first_observed = old->second.first_observed;
            current.role = old->second.role;
        } else {
            current.first_observed = observed.QuadPart;
        }
        app.first_observed = current.first_observed;
        app.role = current.role;
        app.path = current.path;
        app.memory = static_cast<double>(entry.working_set) / mib;

        if (old != prior.end() && old->second.creation == current.creation &&
            old->second.time <= current.time && interval > 0 && snapshot.cores) {
            const double capacity = interval * 10'000'000. * snapshot.cores;
            app.cpu = std::clamp(100. * static_cast<double>(current.time - old->second.time) / capacity, 0., 100.);
            if (old->second.io_known && current.read >= old->second.read &&
                current.write >= old->second.write) {
                app.disk_read = static_cast<double>(current.read - old->second.read) / (interval * mib);
                app.disk_write = static_cast<double>(current.write - old->second.write) / (interval * mib);
                app.io = app.disk_read + app.disk_write;
            }
        }
        next.emplace(app.pid, std::move(current));
        snapshot.apps.push_back(std::move(app));
    }
    prior = std::move(next);
    return true;
}

const char* chromium_role(const wchar_t* command) {
    if (!command || !*command) return "";
    int count{};
    const auto arguments = CommandLineToArgvW(command, &count);
    if (!arguments) return "";
    struct Release { wchar_t** value; ~Release() { LocalFree(value); } } release{arguments};
    std::wstring_view type, subtype;
    for (int i = 1; i < count; ++i) {
        const std::wstring_view argument(arguments[i]);
        if (argument == L"--") break;
        if (argument.starts_with(L"--type=")) type = argument.substr(7);
        if (argument.starts_with(L"--utility-sub-type=")) subtype = argument.substr(19);
    }
    if (type.empty()) return "Browser";
    if (type == L"renderer") return "Renderer";
    if (type == L"gpu-process") return "GPU Process";
    if (type == L"crashpad-handler") return "Crashpad";
    if (type == L"utility") {
        if (subtype == L"network.mojom.NetworkService") return "Utility: Network Service";
        if (subtype == L"storage.mojom.StorageService") return "Utility: Storage Service";
        if (subtype == L"audio.mojom.AudioService") return "Utility: Audio Service";
        return "Utility Process";
    }
    return "";
}

struct BrowserRole {
    ProcessIdentity identity;
    const char* label;
};

struct WmiProperty {
    VARIANT value{};
    ~WmiProperty() { VariantClear(&value); }

    std::wstring_view text() const {
        return value.vt == VT_BSTR && value.bstrVal ?
            std::wstring_view(value.bstrVal, SysStringLen(value.bstrVal)) : std::wstring_view{};
    }
};

DWORD wmi_process_id(IWbemClassObject& record) {
    WmiProperty pid;
    if (FAILED(record.Get(L"ProcessId", 0, &pid.value, nullptr, nullptr))) return 0;
    return pid.value.vt == VT_I4 ? static_cast<DWORD>(pid.value.lVal) :
        pid.value.vt == VT_UI4 ? static_cast<DWORD>(pid.value.ulVal) : 0;
}

void query_process_rows(const std::wstring& query, const auto& consume) {
    if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) return;
    struct ComScope { ~ComScope() { CoUninitialize(); } } com;
    using Microsoft::WRL::ComPtr;
    ComPtr<IWbemLocator> locator;
    if (FAILED(CoCreateInstance(CLSID_WbemLocator, nullptr, CLSCTX_INPROC_SERVER,
                               IID_IWbemLocator, reinterpret_cast<void**>(locator.GetAddressOf())))) return;
    struct WmiString {
        BSTR value;
        ~WmiString() { SysFreeString(value); }
    };
    const WmiString name_space{SysAllocString(L"ROOT\\CIMV2")}, language{SysAllocString(L"WQL")},
        filter{SysAllocString(query.c_str())};
    if (!name_space.value || !language.value || !filter.value) return;
    ComPtr<IWbemServices> services;
    if (FAILED(locator->ConnectServer(name_space.value, nullptr, nullptr, nullptr, WBEM_FLAG_CONNECT_USE_MAX_WAIT,
                                     nullptr, nullptr, services.GetAddressOf())) ||
        FAILED(CoSetProxyBlanket(services.Get(), RPC_C_AUTHN_WINNT, RPC_C_AUTHZ_NONE, nullptr,
                                RPC_C_AUTHN_LEVEL_CALL, RPC_C_IMP_LEVEL_IMPERSONATE, nullptr, EOAC_NONE))) return;
    ComPtr<IEnumWbemClassObject> results;
    if (FAILED(services->ExecQuery(language.value, filter.value, WBEM_FLAG_FORWARD_ONLY | WBEM_FLAG_RETURN_IMMEDIATELY,
                                  nullptr, results.GetAddressOf()))) return;

    const auto deadline = Clock::now() + std::chrono::milliseconds(500);
    while (Clock::now() < deadline) {
        ComPtr<IWbemClassObject> record;
        ULONG count{};
        const auto status = results->Next(50, 1, record.GetAddressOf(), &count);
        if (status == WBEM_S_TIMEDOUT && !count) continue;
        if (FAILED(status) || !count) break;
        consume(*record.Get());
    }
}

std::vector<BrowserRole> query_browser_roles(const std::vector<ProcessIdentity>& pending) {
    std::wstring query = L"SELECT ProcessId, CommandLine FROM Win32_Process WHERE ";
    for (std::size_t i = 0; i < pending.size(); ++i) {
        if (i) query += L" OR ";
        query += L"ProcessId=" + std::to_wstring(pending[i].pid);
    }

    std::vector<BrowserRole> roles;
    query_process_rows(query, [&](IWbemClassObject& record) {
        const auto id = wmi_process_id(record);
        const auto match = std::ranges::find(pending, id, &ProcessIdentity::pid);
        if (match == pending.end()) return;
        WmiProperty command;
        if (FAILED(record.Get(L"CommandLine", 0, &command.value, nullptr, nullptr)) || command.text().empty() ||
            process_identity(id) != *match) return;
        roles.push_back({*match, chromium_role(command.value.bstrVal)});
    });
    return roles;
}

void sample_browser_roles(PerformanceSnapshot& snapshot, std::unordered_map<DWORD, Timing>& prior,
                          std::future<std::vector<BrowserRole>>& query) {
    if (query.valid() && query.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        try {
            for (const auto& role : query.get()) {
                const auto app = std::ranges::find(snapshot.apps, role.identity, &App::identity);
                if (app != snapshot.apps.end()) app->role = prior.at(app->pid).role = role.label;
            }
        } catch (const std::exception&) {
            // The process table can still use executable names.
        }
    }
    if (query.valid()) return;

    constexpr std::size_t batch_limit = 48;
    std::vector<ProcessIdentity> pending;
    for (auto& app : snapshot.apps) {
        if (pending.size() == batch_limit) break;
        if (app.creation && !app.role && browser_image(app.name)) {
            pending.push_back(app.identity());
            app.role = prior.at(app.pid).role = "";
        }
    }
    if (pending.empty()) return;
    try {
        query = std::async(std::launch::async, query_browser_roles, std::move(pending));
    } catch (const std::exception&) {
        // A failed role lookup leaves the executable name available.
    }
}

double wmi_counter(IWbemClassObject& record, const wchar_t* name) {
    WmiProperty property;
    if (FAILED(record.Get(name, 0, &property.value, nullptr, nullptr))) return missing;
    if (property.value.vt == VT_UI8) return static_cast<double>(property.value.ullVal);
    if (property.value.vt == VT_UI4) return static_cast<double>(property.value.ulVal);
    if (property.value.vt == VT_I4 && property.value.lVal >= 0) return static_cast<double>(property.value.lVal);
    const auto text = property.text();
    if (text.empty()) return missing;
    wchar_t* end{};
    const auto number = std::wcstod(text.data(), &end);
    return end == text.data() + text.size() && std::isfinite(number) && number >= 0. ? number : missing;
}

struct WmiProcessCounters {
    std::string name;
    std::wstring creation;
    double cpu_ticks{missing}, io_bytes{missing};
    double memory{missing}, cpu{missing}, io{missing};
    std::int64_t first_observed{};
};
struct ProcessCounterSample {
    Clock::time_point sampled_at;
    std::int64_t qpc{};
    std::unordered_map<DWORD, WmiProcessCounters> processes;
};

ProcessCounterSample query_process_counters() {
    ProcessCounterSample sample;
    query_process_rows(L"SELECT ProcessId, Name, CreationDate, KernelModeTime, UserModeTime, WorkingSetSize, "
                       L"ReadTransferCount, WriteTransferCount FROM Win32_Process",
        [&](IWbemClassObject& record) {
            const auto pid = wmi_process_id(record);
            WmiProperty name, creation;
            if (!pid || FAILED(record.Get(L"Name", 0, &name.value, nullptr, nullptr)) ||
                FAILED(record.Get(L"CreationDate", 0, &creation.value, nullptr, nullptr)) ||
                name.text().empty() || creation.text().empty()) return;
            WmiProcessCounters readings;
            readings.name = utf8(name.text());
            readings.creation = creation.text();
            readings.cpu_ticks = wmi_counter(record, L"KernelModeTime") + wmi_counter(record, L"UserModeTime");
            readings.io_bytes = wmi_counter(record, L"ReadTransferCount") + wmi_counter(record, L"WriteTransferCount");
            readings.memory = wmi_counter(record, L"WorkingSetSize") / mib;
            sample.processes.emplace(pid, std::move(readings));
        });
    LARGE_INTEGER qpc{};
    QueryPerformanceCounter(&qpc);
    sample.qpc = qpc.QuadPart;
    sample.sampled_at = Clock::now();
    return sample;
}

class ProcessCounterFallback {
public:
    void sample(PerformanceSnapshot& output) {
        using namespace std::chrono;
        if (pending_.valid() && pending_.wait_for(seconds(0)) == std::future_status::ready) {
            try {
                update(pending_.get(), output.cores);
            } catch (const std::exception&) {
                // The handle-based readings are still available.
            }
        }
        const bool current = Clock::now() - last_.sampled_at < seconds(4);
        bool need_fallback{};
        for (auto& app : output.apps) {
            if (app.creation && std::isfinite(app.memory) && std::isfinite(app.io)) continue;
            need_fallback = true;
            if (!current) continue;
            const auto found = last_.processes.find(app.pid);
            if (found == last_.processes.end() || _stricmp(app.name.c_str(), found->second.name.c_str()) != 0) continue;
            const auto& readings = found->second;
            if (!std::isfinite(app.memory)) app.memory = readings.memory;
            if (!app.creation) {
                app.cpu = readings.cpu;
                app.first_observed = readings.first_observed;
            }
            if (!std::isfinite(app.io)) app.io = readings.io;
        }
        if (need_fallback && !pending_.valid()) {
            try {
                pending_ = std::async(std::launch::async, query_process_counters);
            } catch (const std::exception&) {
                // Retry on a later refresh.
            }
        }
    }

private:
    void update(ProcessCounterSample sample, unsigned cores) {
        if (sample.processes.empty()) return;
        const auto elapsed = std::chrono::duration<double>(sample.sampled_at - last_.sampled_at).count();
        for (auto& [pid, row] : sample.processes) {
            const auto old = last_.processes.find(pid);
            const bool same_process = old != last_.processes.end() && row.creation == old->second.creation;
            row.first_observed = same_process ? old->second.first_observed : sample.qpc;
            if (!same_process || elapsed <= 0.) continue;
            const auto cpu_time = row.cpu_ticks - old->second.cpu_ticks;
            const auto io = row.io_bytes - old->second.io_bytes;
            if (cores && cpu_time >= 0.)
                row.cpu = std::clamp(100. * cpu_time / (elapsed * 10'000'000. * cores), 0., 100.);
            if (io >= 0.) row.io = io / (mib * elapsed);
        }
        last_ = std::move(sample);
    }

    ProcessCounterSample last_;
    std::future<ProcessCounterSample> pending_;
};

void sample_threads(PerformanceSnapshot& output, ProcessIdentity identity, std::vector<ThreadSample>& prior,
                    double interval) {
    std::vector<DriverThread> threads;
    DWORD error{};
    if (!read_thread_snapshot(identity.pid, threads, error)) {
        output.thread_error = error;
        return;
    }

    output.threads.reserve(threads.size());
    for (const auto& entry : threads) {
        ThreadSample row;
        row.tid = entry.tid;
        row.creation = entry.creation;
        row.kernel = entry.kernel_time;
        row.user = entry.user_time;
        row.base_priority = entry.base_priority;
        const auto old = std::ranges::find(prior, row.tid, &ThreadSample::tid);
        if (old != prior.end() && row.creation == old->creation && interval > 0 &&
            row.kernel >= old->kernel && row.user >= old->user) {
            const auto elapsed = (row.kernel - old->kernel) + (row.user - old->user);
            row.cpu = std::clamp(static_cast<double>(elapsed) / (100'000. * interval), 0., 100.);
        }
        output.threads.push_back(std::move(row));
    }
    prior = output.threads;
}

constexpr const char* labels[] = {"Processor", "Memory", "Disk", "Network"};
constexpr const char* subtitles[] = {"Total CPU utilization", "Physical memory in use", "Physical disk throughput", "Network throughput"};
constexpr const char* units[] = {"%", "GiB", "MiB/s", "Mbps"};
constexpr const char* primary_labels[] = {"Total CPU", "Total memory in use", "Read", "Receive"};
constexpr const char* secondary_labels[] = {"", "", "Write", "Send"};
constexpr ImVec4 colors[] = {{.13f,.37f,.85f,1}, {.47f,.27f,.76f,1}, {.05f,.52f,.37f,1}, {.72f,.32f,.15f,1}};
constexpr ImVec4 second_color{.49f,.31f,.68f,1};
constexpr ImVec4 process_colors[watch_limit] = {
    {.77f,.25f,.18f,1}, {.04f,.51f,.35f,1}, {.55f,.34f,.65f,1}, {.73f,.45f,.04f,1},
    {.04f,.50f,.62f,1}, {.72f,.24f,.52f,1}, {.31f,.53f,.12f,1}, {.45f,.37f,.29f,1},
    {.38f,.37f,.75f,1}, {.65f,.43f,.27f,1}, {.10f,.49f,.49f,1}, {.54f,.34f,.16f,1}
};

std::string value(double x, const char* unit) {
    if (!std::isfinite(x)) return "Unavailable";
    char buffer[48]{};
    if (std::string_view(unit) == "MiB/s" && x < 1.) {
        snprintf(buffer, sizeof(buffer), "%.1f KiB/s", x * 1024.);
    } else snprintf(buffer, sizeof(buffer), "%.1f%s%s", x, unit[0] == '%' ? "" : " ", unit);
    return buffer;
}

void heading(const char* label, float size) {
    ImGui::SetWindowFontScale(size);
    ImGui::TextUnformatted(label);
    ImGui::SetWindowFontScale(1.f);
}
}

class Performance::Impl {
public:
    Impl() : worker_([this](std::stop_token stop) { run(stop); }) {}

    void set_device(ID3D11Device* device) {
        if (!icons_) icons_ = std::make_unique<ProcessIcons>(device);
    }

    void inspect(std::uint32_t pid, bool live_packets) {
        inspect_pid_ = pid;
        inspect_packets_ = live_packets;
    }

    bool detail_ready() const {
        const auto snapshot = snapshot_.load();
        return snapshot && detail_app_ && snapshot->detail.target.identity == detail_app_->identity() &&
            snapshot->detail.visible && !snapshot->detail.points.empty() &&
            std::ranges::any_of(snapshot->threads, [](const auto& thread) { return thread.creation != 0; });
    }

    bool detail_transfers_ready() const {
        const auto snapshot = snapshot_.load();
        if (!snapshot || !detail_app_ || snapshot->detail.target.identity != detail_app_->identity()) return false;
        const auto& points = snapshot->detail.points;
        return std::ranges::any_of(points, [](const auto& point) { return point.disk_write > 0. && point.write_iops > 0.; })
            && std::ranges::any_of(points, [](const auto& point) { return point.rx > 0. && point.tx > 0.; });
    }

    std::optional<PacketTarget> take_packet_target() {
        return std::exchange(packet_target_, {});
    }

    bool ready() const {
        const auto snapshot = snapshot_.load();
        return snapshot && snapshot->samples.size() > 1 && snapshot->process_snapshot &&
            !snapshot->apps.empty() && std::isfinite(snapshot->samples.back().metrics[0].primary) &&
            std::isfinite(snapshot->samples.back().metrics[1].primary);
    }

    void find_process(std::uint32_t pid) {
        close_details();
        focused_pid_ = pid;
        std::snprintf(search_.data(), search_.size(), "%lu", static_cast<unsigned long>(pid));
    }

    void show_disk() { selected_ = 2; }

    void set_network_source(std::shared_ptr<const Snapshot> source) {
        if (source != ui_network_) {
            ui_network_ = source;
            network_source_.store(std::move(source));
        }
    }

    void request_watch(std::uint32_t pid) {
        if (startup_watches_.size() < watch_limit &&
            std::ranges::find(startup_watches_, pid) == startup_watches_.end())
            startup_watches_.push_back(pid);
    }

    std::size_t ready_watches() const {
        const auto snapshot = snapshot_.load();
        return snapshot ? static_cast<std::size_t>(std::ranges::count_if(snapshot->watched, [](const auto& track) {
            return std::ranges::any_of(track.points, [](const auto& point) {
                return std::isfinite(point.cpu) && std::isfinite(point.memory);
            });
        })) : 0;
    }

    bool watched_transfers_ready() const {
        const auto snapshot = snapshot_.load();
        return snapshot && std::ranges::any_of(snapshot->watched, [](const auto& track) {
            const bool io = std::ranges::any_of(track.points, [](const auto& point) { return point.io > 0.; });
            const bool network = std::ranges::any_of(track.points, [](const auto& point) {
                return point.rx > 0. || point.tx > 0.;
            });
            return io && network;
        });
    }

    void overview(std::span<const DiskRate> disk_rates, bool disk_loss, bool disk_capture) {
        const auto snapshot = snapshot_.load();
        if (snapshot && snapshot->process_snapshot && !startup_watches_.empty()) {
            for (const auto pid : startup_watches_) {
                const auto app = std::ranges::find(snapshot->apps, pid, &App::pid);
                if (app != snapshot->apps.end()) toggle_watch(*app, true);
            }
            startup_watches_.clear();
        }
        const auto* latest = snapshot && !snapshot->samples.empty() ? &snapshot->samples.back() : nullptr;
        const bool counter_disk = latest && std::isfinite(latest->metrics[2].primary) &&
            std::isfinite(latest->metrics[2].secondary);
        const bool trace_disk = !counter_disk && !disk_rates.empty();
        const auto disk_reading = trace_disk ? Metric{disk_rates.back().read_bytes_per_second / mib,
            disk_rates.back().write_bytes_per_second / mib} : Metric{};
        heading("System performance", 1.65f);
        ImGui::TextDisabled("Live readings from Windows, updated once per second");
        ImGui::Spacing();
        if (ImGui::BeginTable("PerfSummary", 4, ImGuiTableFlags_SizingStretchSame)) {
            ImGui::TableNextRow();
            for (int i = 0; i < 4; ++i) {
                ImGui::TableSetColumnIndex(i);
                ImGui::PushID(i);
                const bool selected = i == selected_;
                const auto& style = ImGui::GetStyle();
                ImGui::PushStyleColor(ImGuiCol_ChildBg, selected ? style.Colors[ImGuiCol_FrameBgHovered]
                                                               : style.Colors[ImGuiCol_FrameBg]);
                ImGui::BeginChild("metric", ImVec2(0, ImGui::GetTextLineHeightWithSpacing()*5.1f),
                    ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding);
                if (ImGui::Selectable(labels[i], selected)) selected_ = i;
                const auto reading = i == 2 && trace_disk ? disk_reading : latest ? latest->metrics[i] : Metric{};
                heading(value(reading.primary, units[i]).c_str(), 1.42f);
                if (i >= 2 && std::isfinite(reading.secondary)) {
                    ImGui::TextDisabled("%s %s", secondary_labels[i], value(reading.secondary, units[i]).c_str());
                } else if (i == 1 && latest && std::isfinite(latest->ram_total)) {
                    ImGui::TextDisabled("of %s", value(latest->ram_total, units[i]).c_str());
                } else if (i == 0 && snapshot && snapshot->cores) {
                    ImGui::TextDisabled("%u logical processors", snapshot->cores);
                }
                ImGui::EndChild();
                ImGui::PopStyleColor();
                ImGui::PopID();
            }
            ImGui::EndTable();
        }
        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();
        const bool disk = selected_ == 2, network = selected_ == 3;
        const bool compare = !watched_.empty();
        heading(disk && disk_view_ == 3 ? "Process I/O throughput" : subtitles[selected_], 1.28f);
        ImGui::TextDisabled("Last 60 seconds");
        if (!latest) return;

        if (disk || network) {
            constexpr const char* disk_views[] = {"Read + write", "Read", "Write", "All process I/O"};
            constexpr const char* network_views[] = {"Receive + send", "Receive", "Send"};
            ImGui::SameLine();
            ImGui::SetNextItemWidth(154.f);
            if (disk) ImGui::Combo("##disk-view", &disk_view_, disk_views, std::size(disk_views));
            else ImGui::Combo("##network-view", &network_view_, network_views, std::size(network_views));
        }
        const bool process_io = disk && disk_view_ == 3;
        if (compare && !process_io) {
            ImGui::SameLine();
            ImGui::Checkbox("Show system total", &show_total_);
        }
        const bool render_total = !process_io && (!compare || show_total_);
        const bool memory_mib = selected_ == 1 && !render_total;
        const auto* chart_unit = memory_mib ? "MiB" : units[selected_];
        if (compare) {
            ImGui::SameLine();
            ImGui::SetNextItemWidth(180.f);
            if (ImGui::BeginCombo("##tracks", (std::to_string(watched_.size()) + " watched").c_str())) {
                std::optional<WatchTarget> remove;
                for (const auto& app : watched_) {
                    ImGui::PushID(app.legend.c_str());
                    ImGui::TextColored(process_colors[app.color], "%s", app.label.c_str());
                    const auto track = std::ranges::find(snapshot->watched, app.target, &ProcessHistory::target);
                    if (track != snapshot->watched.end() && !track->points.empty()) {
                        const auto& point = track->points.back();
                        ImGui::SameLine();
                        if (track->visible)
                            ImGui::TextDisabled("%s", value(process_reading(point, memory_mib), chart_unit).c_str());
                        else ImGui::TextDisabled("Exited or unavailable");
                    }
                    ImGui::SameLine();
                    if (ImGui::SmallButton("Remove")) remove = app.target;
                    ImGui::PopID();
                }
                if (ImGui::Selectable("Clear all")) {
                    watched_.clear();
                    publish_watches();
                } else if (remove) {
                    std::erase_if(watched_, [&](const auto& app) { return app.target == *remove; });
                    publish_watches();
                }
                ImGui::EndCombo();
            }
        }
        if (process_io && !compare) {
            ImGui::TextDisabled("Watch a process in Process activity to see its I/O.");
            return;
        }
        if (disk && render_total && trace_disk) ImGui::TextDisabled("System disk source is ETW physical transfers.");
        if (compare && (network || (disk && !process_io))) {
            if (!has_transfer_source(ui_network_.get()))
                ImGui::TextDisabled("Start a live trace to see per-process transfer rates.");
            else if (disk_loss || ui_network_->trace.live_delivery_lost)
                ImGui::TextDisabled("Trace lost events. Per-process rates may be partial.");
        }
        const auto system_reading = [&](const Metric& entry) {
            if (disk) return transfer_reading(disk_view_, entry.primary, entry.secondary);
            if (network) return transfer_reading(network_view_, entry.primary, entry.secondary);
            return entry.primary;
        };
        std::array<double, history_limit> times{}, readings{};
        int count{};
        bool have_system_reading{};
        double ymax = disk || network || memory_mib ? .05 : 1.;
        const auto add_system_point = [&](double time, double amount) {
            times[count] = time;
            readings[count++] = amount;
            if (std::isfinite(amount)) {
                have_system_reading = true;
                ymax = std::max(ymax, amount * 1.15);
            }
        };
        if (render_total && disk && trace_disk) {
            for (const auto& sample : disk_rates.last(std::min<std::size_t>(disk_rates.size(), history_limit))) {
                add_system_point(sample.midpoint - disk_rates.back().midpoint - .5,
                    system_reading({sample.read_bytes_per_second / mib, sample.write_bytes_per_second / mib}));
            }
        } else if (render_total) {
            for (const auto& sample : snapshot->samples)
                add_system_point(sample.seconds - latest->seconds, system_reading(sample.metrics[selected_]));
        }
        if (render_total && !have_system_reading) {
            if (disk && !disk_capture)
                ImGui::TextDisabled("System disk rate unavailable. Start a live trace for ETW disk measurements.");
            else
                ImGui::TextDisabled("Waiting for a system reading.");
        }
        if (compare) {
            for (const auto& series : snapshot->watched) {
                for (const auto& point : series.points) {
                    const double reading = process_reading(point, memory_mib);
                    if (std::isfinite(reading) && point.seconds >= latest->seconds - 60.)
                        ymax = std::max(ymax, reading * 1.15);
                }
            }
        }
        if (render_total && selected_ == 0) ymax = 100.;
        if (render_total && selected_ == 1 && latest->ram_total > 0) ymax = latest->ram_total;
        constexpr const char* disk_system[] = {"System read + write", "System read", "System write"};
        constexpr const char* network_system[] = {"Adapters receive + send", "Adapters receive", "Adapters send"};
        const auto* system_label = disk && !process_io ? disk_system[disk_view_] :
            network ? network_system[network_view_] : primary_labels[selected_];
        ImGui::PushID(selected_);
        if (ImPlot::BeginPlot("##system-history", ImVec2(-1, ImGui::GetContentRegionAvail().y),
                             ImPlotFlags_NoMenus | ImPlotFlags_NoBoxSelect)) {
            ImPlot::SetupAxes(nullptr, chart_unit, ImPlotAxisFlags_Lock | ImPlotAxisFlags_NoHighlight,
                             ImPlotAxisFlags_Lock | ImPlotAxisFlags_NoHighlight);
            ImPlot::SetupAxesLimits(-60., 0., 0., ymax, ImPlotCond_Always);
            ImPlot::SetupAxisFormat(ImAxis_X1, "%.0f s");
            ImPlot::SetupLegend(compare ? ImPlotLocation_East : ImPlotLocation_NorthWest,
                compare ? ImPlotLegendFlags_Outside : ImPlotLegendFlags_Horizontal);
            if (have_system_reading) {
                auto fill = colors[selected_]; fill.w = .14f;
                ImPlot::SetNextFillStyle(fill);
                ImPlot::PlotShaded(system_label, times.data(), readings.data(), count, 0.);
                ImPlot::SetNextLineStyle(colors[selected_], 2.5f);
                ImPlot::PlotLine(system_label, times.data(), readings.data(), count);
            }
            if (compare) {
                for (const auto& app : watched_) {
                    const auto track = std::ranges::find(snapshot->watched, app.target, &ProcessHistory::target);
                    if (track == snapshot->watched.end()) continue;
                    int n{};
                    for (const auto& point : track->points) {
                        times[n] = point.seconds - latest->seconds;
                        readings[n++] = process_reading(point, memory_mib);
                    }
                    ImPlot::SetNextLineStyle(process_colors[app.color], 2.f);
                    ImPlot::SetNextMarkerStyle(ImPlotMarker_Circle, 2.f, process_colors[app.color], 0,
                                               process_colors[app.color]);
                    ImPlot::PlotLine(app.legend.c_str(), times.data(), readings.data(), n);
                }
            }
            ImPlot::EndPlot();
        }
        ImGui::PopID();
    }

    bool activity() {
        const auto snapshot = snapshot_.load();
        if (auto result = action_result_.exchange({})) notice_ = *result;
        if (snapshot && inspect_pid_) {
            const auto app = std::ranges::find(snapshot->apps, *inspect_pid_, &App::pid);
            if (app != snapshot->apps.end()) {
                open_details(*app);
                if (inspect_packets_ && app->creation) packet_target_ = PacketTarget{app->identity(), app->name};
                inspect_packets_ = false;
                inspect_pid_.reset();
            }
        }
        if (detail_app_) {
            draw_process_details(snapshot.get());
            confirm_action();
            return false;
        }
        heading("Process activity", 1.65f);
        const bool available = snapshot && snapshot->process_snapshot;
        if (available) {
            std::erase_if(selection_, [&](const ProcessIdentity& identity) {
                return std::ranges::none_of(snapshot->apps, [&](const App& app) { return app.identity() == identity; });
            });
        }
        const auto toolbar_width = ImGui::GetContentRegionAvail().x;
        ImGui::SetNextItemWidth(std::clamp(toolbar_width * .29f, 160.f, 320.f));
        if (ImGui::InputTextWithHint("##process-filter", "Search by name, role or PID", search_.data(), search_.size()))
            focused_pid_.reset();
        ImGui::SameLine();
        const bool grouping_changed = ImGui::Checkbox("Group subprocesses", &group_processes_);
        ImGui::SameLine();
        ImGui::BeginDisabled(!available);
        if (ImGui::Button("Actions")) ImGui::OpenPopup("##process-actions");
        ImGui::EndDisabled();
        bool show_charts{};
        if (!watched_.empty()) {
            ImGui::SameLine();
            show_charts = ImGui::Button("Show on charts");
        }
        if (!selection_.empty() || !watched_.empty()) {
            std::string status;
            if (!selection_.empty()) status = std::to_string(selection_.size()) + " selected";
            if (!watched_.empty()) {
                if (!status.empty()) status += "  |  ";
                status += std::to_string(watched_.size()) + " watched";
            }
            const auto used = ImGui::GetItemRectMax().x - ImGui::GetWindowPos().x;
            if (used + ImGui::CalcTextSize(status.c_str()).x + 24.f < toolbar_width) ImGui::SameLine();
            ImGui::AlignTextToFramePadding();
            ImGui::TextDisabled("%s", status.c_str());
        }
        if (!notice_.empty()) ImGui::TextWrapped("%s", notice_.c_str());
        if (!available) {
            ImGui::TextDisabled("Process readings are unavailable.");
            confirm_action();
            return show_charts;
        }
        if (!ImGui::GetIO().WantTextInput && ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_A)) select_all_ = true;
        const auto scale = ImGui::GetFontSize() / 16.f;
        ImGui::Spacing();
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(4.f * scale, 2.f * scale));
        ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(8.f * scale, 3.f * scale));
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, scale);
        const auto flags = ImGuiTableFlags_RowBg | ImGuiTableFlags_Sortable | ImGuiTableFlags_Resizable |
                           ImGuiTableFlags_ScrollY | ImGuiTableFlags_NoBordersInBodyUntilResize |
                           ImGuiTableFlags_SizingStretchProp;
        if (!ImGui::BeginTable("AppActivityV3", 9, flags, ImVec2(-1, -1))) {
            ImGui::PopStyleVar(3);
            return show_charts;
        }
        ImGui::TableSetupColumn("", ImGuiTableColumnFlags_NoSort | ImGuiTableColumnFlags_WidthFixed, 20.f * scale);
        ImGui::TableSetupColumn("Process", 0, 3.f);
        ImGui::TableSetupColumn("CPU", ImGuiTableColumnFlags_DefaultSort | ImGuiTableColumnFlags_PreferSortDescending, .75f);
        ImGui::TableSetupColumn("Memory", ImGuiTableColumnFlags_PreferSortDescending, .9f);
        ImGui::TableSetupColumn("PID", 0, .56f);
        ImGui::TableSetupColumn("Threads", 0, .56f);
        ImGui::TableSetupColumn("Process I/O", ImGuiTableColumnFlags_PreferSortDescending, 1.f);
        ImGui::TableSetupColumn("Network", ImGuiTableColumnFlags_PreferSortDescending, 1.f);
        ImGui::TableSetupColumn("Watch", ImGuiTableColumnFlags_NoSort | ImGuiTableColumnFlags_WidthFixed, 47.f * scale);
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableHeadersRow();
        auto* sort = ImGui::TableGetSortSpecs();
        const bool search_changed = search_changed_ != search_.data();
        if (snapshot != activity_snapshot_ || search_changed || grouping_changed ||
            focused_pid_ != previous_focus_ || (sort && sort->SpecsDirty)) {
            search_changed_ = search_.data();
            previous_focus_ = focused_pid_;
            const auto column = sort && sort->SpecsCount ? sort->Specs[0].ColumnIndex : 2;
            const auto ascending = sort && sort->SpecsCount && sort->Specs[0].SortDirection == ImGuiSortDirection_Ascending;
            rebuild_process_groups(*snapshot, column, ascending, search_changed || grouping_changed);
            activity_snapshot_ = snapshot;
            if (sort) sort->SpecsDirty = false;
        }
        process_rows_.clear();
        visible_.clear();
        for (const auto& group : process_groups_) {
            const bool grouped = group.members.size() > 1;
            if (grouped) {
                process_rows_.push_back({&group});
                if (!group_expanded(group.root->identity())) continue;
            }
            for (const auto* app : group.visible_members) {
                process_rows_.push_back({grouped ? &group : nullptr, app});
                visible_.push_back(app);
            }
        }
        if (select_all_) {
            selection_.clear();
            selection_.reserve(visible_.size());
            for (const auto* app : visible_) selection_.push_back(app->identity());
            select_all_ = false;
        }
        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(process_rows_.size()));
        const auto row_height = ImGui::GetFrameHeight() + 2 * ImGui::GetStyle().CellPadding.y;
        while (clipper.Step()) for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
            const auto& row = process_rows_[i];
            ImGui::TableNextRow(ImGuiTableRowFlags_None, row_height);
            if (!row.app) {
                draw_process_group(*row.group);
                continue;
            }
            const auto& app = *row.app;
            ImGui::PushID(static_cast<int>(app.pid));
            ImGui::PushID(std::to_string(app.creation).c_str());
            const auto watching = std::ranges::find(watched_, WatchTarget{app.identity()}, &WatchedApp::target);
            bool checked = watching != watched_.end();
            bool selected = is_selected(app.identity());
            ImGui::TableNextColumn();
            if (ImGui::Checkbox("##select", &selected)) {
                if (ImGui::GetIO().KeyShift) select_range(app);
                else {
                    if (selected) selection_.push_back(app.identity());
                    else std::erase(selection_, app.identity());
                    selection_anchor_ = app.identity();
                }
            }
            ImGui::TableNextColumn();
            if (row.group) ImGui::Indent();
            if (icons_ && (!row.group || (!app.path.empty() && app.path != row.group->root->path))) {
                icons_->draw(app.path);
                ImGui::SameLine(0, 7.f * scale);
            }
            ImGui::AlignTextToFramePadding();
            if (checked) ImGui::PushStyleColor(ImGuiCol_Text, process_colors[watching->color]);
            auto label = std::string(process_label(app));
            if (!row.group && app.role && *app.role) label += " (" + app.name + ")";
            std::ranges::replace(label, '#', ' ');
            label += "###process";
            const auto hovered_column = ImGui::TableGetHoveredColumn();
            const bool over_checkbox = hovered_column == 0 || hovered_column == ImGui::TableGetColumnCount() - 1;
            const auto row_flags = ImGuiSelectableFlags_AllowDoubleClick |
                (over_checkbox ? ImGuiSelectableFlags_None : ImGuiSelectableFlags_SpanAllColumns);
            const bool activate = ImGui::Selectable(label.c_str(), is_selected(app.identity()), row_flags);
            if (checked) ImGui::PopStyleColor();
            if (row.group) ImGui::Unindent();
            if (activate) {
                const bool double_click = ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);
                const bool shift = ImGui::GetIO().KeyShift, ctrl = ImGui::GetIO().KeyCtrl;
                if (!shift && !ctrl) {
                    if (double_click && last_clicked_process_ == app.identity()) {
                        open_details(app);
                    } else {
                        selection_ = {app.identity()};
                        selection_anchor_ = app.identity();
                        last_clicked_process_ = ImGui::IsMouseReleased(ImGuiMouseButton_Left) ?
                            std::optional(app.identity()) : std::nullopt;
                    }
                } else if (!double_click) {
                    last_clicked_process_.reset();
                    if (shift) select_range(app);
                    else {
                        if (is_selected(app.identity())) std::erase(selection_, app.identity());
                        else selection_.push_back(app.identity());
                        selection_anchor_ = app.identity();
                    }
                }
            }
            if (!over_checkbox)
                ImGui::OpenPopupOnItemClick("##process-menu", ImGuiPopupFlags_MouseButtonRight);
            if (ImGui::BeginPopup("##process-menu")) {
                process_menu(*snapshot, &app);
                ImGui::EndPopup();
            }
            draw_process_readings(app, app.pid);
            ImGui::TableNextColumn();
            ImGui::BeginDisabled(!app.creation || (!checked && watched_.size() == watch_limit));
            if (ImGui::Checkbox("##watch", &checked)) toggle_watch(app, checked);
            ImGui::EndDisabled();
            ImGui::PopID();
            ImGui::PopID();
        }
        ImGui::EndTable();
        ImGui::PopStyleVar(3);
        if (ImGui::BeginPopup("##process-actions")) {
            process_menu(*snapshot, nullptr);
            ImGui::EndPopup();
        }
        confirm_action();
        return show_charts;
    }

private:
    enum class Action { end, end_elevated, suspend, resume };
    struct ActionRequest {
        Action action;
        std::vector<App> apps;
        std::optional<ThreadIdentity> thread;
        std::string group_name{};
    };

    static bool actionable(const App& app) {
        return app.creation && app.pid > 4 && app.pid != GetCurrentProcessId();
    }

    bool is_selected(ProcessIdentity identity) const {
        return std::ranges::find(selection_, identity) != selection_.end();
    }

    bool group_expanded(ProcessIdentity root) const {
        return std::ranges::find(expanded_process_groups_, root) != expanded_process_groups_.end();
    }

    void rebuild_process_groups(const PerformanceSnapshot& snapshot, int column, bool ascending, bool new_filter) {
        const auto term = lower_process_text(search_changed_);
        const bool group_processes = group_processes_ && !focused_pid_;
        std::unordered_map<DWORD, const App*> processes;
        if (group_processes) {
            for (const auto& app : snapshot.apps) processes.emplace(app.pid, &app);
            std::erase_if(expanded_process_groups_, [&](const ProcessIdentity& identity) {
                const auto process = processes.find(identity.pid);
                return process == processes.end() || process->second->identity() != identity;
            });
        }
        std::unordered_map<DWORD, std::size_t> root_indices;
        std::vector<ProcessIdentity> previous_matches;
        if (!term.empty() && !new_filter) {
            for (const auto& group : process_groups_) previous_matches.push_back(group.root->identity());
        }
        process_groups_.clear();
        for (const auto& app : snapshot.apps) {
            const auto* root = group_processes ? processes.at(app.group_root.pid) : &app;
            const auto [index, inserted] = root_indices.try_emplace(root->pid, process_groups_.size());
            if (inserted) process_groups_.push_back({root, {}, {}, {}});
            auto& group = process_groups_[index->second];
            group.members.push_back(&app);
            add_readings(group.totals, app);
            const bool match = focused_pid_ ? app.pid == *focused_pid_ :
                term.empty() || lower_process_text(app.name).contains(term) ||
                lower_process_text(process_label(app)).contains(term) ||
                lower_process_text(group_label(*root)).contains(term) || std::to_string(app.pid).contains(term);
            if (match) group.visible_members.push_back(&app);
        }
        std::erase_if(process_groups_, [](const auto& group) { return group.visible_members.empty(); });
        for (auto& group : process_groups_) {
            const auto identity = group.root->identity();
            if (!term.empty() && group.members.size() > 1 && !group_expanded(identity) &&
                std::ranges::find(previous_matches, identity) == previous_matches.end())
                expanded_process_groups_.push_back(identity);
            std::ranges::sort(group.visible_members, [&](const App* left, const App* right) {
                if (column != network_column && (left == group.root || right == group.root))
                    return left != right && left == group.root;
                return process_less(*left, *left, process_label(*left), *right, *right, process_label(*right),
                                    column, ascending);
            });
        }
        std::ranges::sort(process_groups_, [&](const auto& left, const auto& right) {
            const auto* left_name = left.members.size() > 1 ? group_label(*left.root) : process_label(*left.root);
            const auto* right_name = right.members.size() > 1 ? group_label(*right.root) : process_label(*right.root);
            return process_less(left.totals, *left.root, left_name, right.totals, *right.root, right_name,
                                column, ascending);
        });
    }

    void set_group_selection(const ProcessGroup& group, bool checked, bool replace = false) {
        if (replace) selection_.clear();
        for (const auto* app : group.members) {
            const auto identity = app->identity();
            if (checked && !is_selected(identity)) selection_.push_back(identity);
            if (!checked) std::erase(selection_, identity);
        }
        selection_anchor_ = group.root->identity();
        last_clicked_process_.reset();
    }

    void toggle_group_expansion(ProcessIdentity identity) {
        if (group_expanded(identity)) std::erase(expanded_process_groups_, identity);
        else expanded_process_groups_.push_back(identity);
    }

    void draw_process_group(const ProcessGroup& group) {
        const auto identity = group.root->identity();
        const auto open = group_expanded(identity);
        const auto selected_count = std::ranges::count_if(group.members, [&](const App* app) {
            return is_selected(app->identity());
        });
        bool selected = static_cast<std::size_t>(selected_count) == group.members.size();
        ImGui::PushID(static_cast<int>(identity.pid));
        ImGui::PushID(std::to_string(identity.creation).c_str());
        ImGui::PushID("group");
        ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0, ImGui::GetColorU32(ImGuiCol_Header, .45f));
        ImGui::TableSetColumnIndex(0);
        ImGui::PushItemFlag(ImGuiItemFlags_MixedValue, selected_count > 0 && !selected);
        if (ImGui::Checkbox("##select-group", &selected)) set_group_selection(group, selected);
        ImGui::PopItemFlag();
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Select or clear every process in this group.");

        ImGui::TableSetColumnIndex(1);
        const auto extent = ImGui::GetFrameHeight();
        const auto disclosure = ImGui::GetCursorScreenPos();
        if (ImGui::InvisibleButton("##expand-group", {extent, extent}, ImGuiButtonFlags_EnableNav))
            toggle_group_expansion(identity);
        const bool over_disclosure = ImGui::IsItemHovered();
        const auto mid = ImVec2(disclosure.x + extent * .5f, disclosure.y + extent * .5f);
        const auto radius = extent * .17f;
        const ImVec2 down[] = {{mid.x - radius, mid.y - radius * .55f}, {mid.x, mid.y + radius * .55f},
                              {mid.x + radius, mid.y - radius * .55f}};
        const ImVec2 right[] = {{mid.x - radius * .55f, mid.y - radius}, {mid.x + radius * .55f, mid.y},
                               {mid.x - radius * .55f, mid.y + radius}};
        ImGui::GetWindowDrawList()->AddPolyline(open ? down : right, 3,
            ImGui::GetColorU32(over_disclosure ? ImGuiCol_Text : ImGuiCol_TextDisabled), ImDrawFlags_None, 1.5f);
        if (over_disclosure) ImGui::SetTooltip(open ? "Collapse processes" : "Expand processes");
        ImGui::SameLine(0, 2.f);
        if (icons_) {
            icons_->draw(group.root->path);
            ImGui::SameLine();
        }
        const auto target = WatchTarget{identity, true};
        const auto watching = std::ranges::find(watched_, target, &WatchedApp::target);
        const bool showing_watch = watching != watched_.end();
        if (showing_watch) ImGui::PushStyleColor(ImGuiCol_Text, process_colors[watching->color]);
        ImGui::AlignTextToFramePadding();
        auto label = std::string(group_label(*group.root));
        std::ranges::replace(label, '#', ' ');
        label += " (" + std::to_string(group.members.size()) + ")###group-name";
        const auto column = ImGui::TableGetHoveredColumn();
        const bool over_control = over_disclosure || column == 0 || column == ImGui::TableGetColumnCount() - 1;
        const auto flags = ImGuiSelectableFlags_AllowDoubleClick |
            (over_control ? ImGuiSelectableFlags_None : ImGuiSelectableFlags_SpanAllColumns);
        if (ImGui::Selectable(label.c_str(), selected, flags)) {
            const bool ctrl = ImGui::GetIO().KeyCtrl, shift = ImGui::GetIO().KeyShift;
            if (!ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) set_group_selection(group, !ctrl || !selected, !ctrl && !shift);
            else if (!ctrl && !shift) toggle_group_expansion(identity);
        }
        if (showing_watch) ImGui::PopStyleColor();
        if (!over_control) ImGui::OpenPopupOnItemClick("##group-menu", ImGuiPopupFlags_MouseButtonRight);
        if (ImGui::BeginPopup("##group-menu")) {
            group_menu(group, selected);
            ImGui::EndPopup();
        }
        draw_process_readings(group.totals, 0);
        ImGui::TableNextColumn();
        bool checked = std::ranges::find(watched_, target, &WatchedApp::target) != watched_.end();
        ImGui::BeginDisabled(!checked && watched_.size() == watch_limit);
        if (ImGui::Checkbox("##watch-group", &checked)) toggle_watch(*group.root, checked, true);
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Watch the combined usage of this group.");
        ImGui::PopID();
        ImGui::PopID();
        ImGui::PopID();
    }

    static void draw_metric(std::string_view text) {
        ImGui::AlignTextToFramePadding();
        const auto width = ImGui::CalcTextSize(text.data(), text.data() + text.size()).x;
        const auto space = ImGui::GetContentRegionAvail().x;
        if (space > width) ImGui::SetCursorPosX(ImGui::GetCursorPosX() + space - width);
        ImGui::TextUnformatted(text.data(), text.data() + text.size());
    }

    static void draw_reading(double reading, const char* unit) {
        if (std::isfinite(reading)) {
            draw_metric(value(reading, unit));
            return;
        }
        ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
        draw_metric("-");
        ImGui::PopStyleColor();
    }

    static void draw_process_readings(const ProcessReadings& readings, DWORD pid) {
        ImGui::TableNextColumn(); heat_cell(readings.cpu / 20.);
        draw_reading(readings.cpu, "%");
        if (!std::isfinite(readings.cpu) && ImGui::IsItemHovered()) ImGui::SetTooltip("CPU reading unavailable.");
        ImGui::TableNextColumn(); heat_cell(readings.memory / 1600.);
        draw_reading(readings.memory, "MiB");
        if (!std::isfinite(readings.memory) && ImGui::IsItemHovered()) ImGui::SetTooltip("Memory reading unavailable.");
        ImGui::TableNextColumn();
        if (pid) draw_metric(std::to_string(pid));
        ImGui::TableNextColumn(); draw_metric(std::to_string(readings.threads));
        ImGui::TableNextColumn(); heat_cell(readings.io / 10.);
        draw_reading(readings.io, "MiB/s");
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip(std::isfinite(readings.io) ?
                "Read and write throughput across files, network and devices." : "Process I/O reading unavailable.");
        ImGui::TableNextColumn();
        const auto network = (readings.rx + readings.tx) / 1024.;
        heat_cell(network / 10.);
        draw_reading(network, "MiB/s");
        if (ImGui::IsItemHovered()) {
            if (std::isfinite(network)) ImGui::SetTooltip("Received %s\nSent %s",
                value(readings.rx / 1024., "MiB/s").c_str(), value(readings.tx / 1024., "MiB/s").c_str());
            else ImGui::SetTooltip("No usable live TCP/UDP sample for this process yet.");
        }
    }

    void select_range(const App& clicked) {
        const auto row = static_cast<int>(std::ranges::find(visible_, &clicked) - visible_.begin());
        const auto anchor = std::ranges::find_if(visible_, [&](const App* item) {
            return selection_anchor_ == item->identity();
        });
        const auto start = anchor == visible_.end() ? row : static_cast<int>(anchor - visible_.begin());
        selection_.clear();
        for (auto index = std::min(start, row); index <= std::max(start, row); ++index)
            selection_.push_back(visible_[index]->identity());
        selection_anchor_ = visible_[start]->identity();
    }

    void open_details(const App& app) {
        last_clicked_process_.reset();
        detail_app_ = app;
        process_network_open_ = false;
        if (app.creation) detail_request_.store(
            std::make_shared<WatchRequest>(WatchRequest{WatchTarget{app.identity()}, app.first_observed}));
        else detail_request_.store({});
        selected_thread_.reset();
    }

    void close_details() {
        detail_app_.reset();
        detail_request_.store({});
        selected_thread_.reset();
    }

    void process_menu(const PerformanceSnapshot& snapshot, const App* context) {
        if (context) {
            if (ImGui::MenuItem("Process details")) open_details(*context);
            if (ImGui::MenuItem("Network", nullptr, false, context->creation != 0)) {
                open_details(*context);
                process_network_open_ = true;
            }
            if (ImGui::MenuItem("Live packets...", nullptr, false, context->creation != 0))
                packet_target_ = PacketTarget{context->identity(), context->name};
            watch_menu_item(*context);
        }
        std::vector<App> targets;
        if (context && !is_selected(context->identity())) {
            if (actionable(*context)) targets.push_back(*context);
        } else {
            for (const auto& app : snapshot.apps)
                if (actionable(app) && is_selected(app.identity())) targets.push_back(app);
        }
        execution_menu(targets);
        ImGui::Separator();
        if (ImGui::MenuItem("Select visible processes", "Ctrl+A")) select_all_ = true;
        if (ImGui::MenuItem("Clear selection", nullptr, false, !selection_.empty())) selection_.clear();
    }

    void group_menu(const ProcessGroup& group, bool selected) {
        watch_menu_item(*group.root, true);
        if (ImGui::MenuItem(selected ? "Clear group selection" : "Select group"))
            set_group_selection(group, !selected, !selected);
        ImGui::Separator();
        std::vector<App> targets;
        if (actionable(*group.root)) targets.push_back(*group.root);
        for (const auto* app : group.members)
            if (app != group.root && actionable(*app)) targets.push_back(*app);
        execution_menu(targets, group_label(*group.root));
    }

    void execution_menu(const std::vector<App>& targets, const char* group = nullptr) {
        if (action_busy_.load()) {
            ImGui::TextDisabled("Processing actions...");
            return;
        }
        std::vector<App> suspended;
        std::vector<App> running;
        for (const auto& app : targets) {
            if (execution_.owns_suspend(app.identity())) suspended.push_back(app);
            else running.push_back(app);
        }
        if (ImGui::MenuItem(group ? "Suspend group..." : "Suspend...", nullptr, false, !running.empty()))
            queue_action({Action::suspend, std::move(running), {}, group ? group : ""});
        if (ImGui::MenuItem(group ? "Resume suspended in group" : "Resume suspended", nullptr, false, !suspended.empty()))
            queue_action({Action::resume, std::move(suspended), {}, group ? group : ""});
        if (ImGui::MenuItem(group ? "End group..." : "End process...", nullptr, false, !targets.empty())) {
            auto ending = targets;
            std::ranges::stable_sort(ending, {}, [](const App& app) { return app.identity() != app.group_root; });
            queue_action({Action::end, std::move(ending), {}, group ? group : ""});
        }
        if (ImGui::MenuItem("End as administrator...", nullptr, false, !group && targets.size() == 1))
            queue_action({Action::end_elevated, targets, {}, {}});
    }

    void queue_action(ActionRequest request) {
        if (request.action == Action::resume) start_action(std::move(request));
        else {
            pending_ = std::move(request);
            confirm_requested_ = true;
        }
    }

    void start_action(ActionRequest request) {
        if (action_busy_.exchange(true)) return;
        notice_ = "Processing actions...";
        try {
            action_worker_ = std::jthread([this, request = std::move(request)] {
                try {
                    action_result_.store(std::make_shared<std::string>(perform_action(request)));
                } catch (...) {
                    action_result_.store(action_failure_);
                }
                action_busy_.store(false);
            });
        } catch (...) {
            action_busy_.store(false);
            notice_ = *action_failure_;
        }
    }

    std::string perform_action(const ActionRequest& request) {
        if (request.action == Action::end_elevated) {
            if (request.apps.size() != 1) return "Select one process for an administrator request.";
            const auto& app = request.apps.front();
            const auto target = app.identity();
            DWORD status{};
            if (const auto error = run_elevated_dashboard_action(L"--end-process-admin " +
                    std::to_wstring(target.pid) + L" " + std::to_wstring(target.creation), status)) {
                if (error == ERROR_CANCELLED) return "Administrator approval was canceled.";
                return "Administrator request failed. " + utf8(windows_error(error));
            }
            if (status == ERROR_ACCESS_DISABLED_BY_POLICY)
                return app.name + " is a Windows critical or protected process.";
            if (status == ERROR_NOT_FOUND) return app.name + " exited or its process identity changed.";
            if (status) return "Windows rejected the end request for " + app.name + ". " + utf8(windows_error(status));
            return "End request accepted for " + app.name + " (" + std::to_string(target.pid) + ").";
        }
        std::size_t done{}, failed{};
        std::string errors;
        const auto result_for = [&](bool ok, DWORD error, const std::string& name, const char* reason = nullptr) {
            if (ok) { ++done; return; }
            if (++failed <= 3) {
                if (!errors.empty()) errors += "\n";
                errors += name + " - " + (reason ? reason : utf8(windows_error(error ? error : ERROR_ACCESS_DENIED)));
            }
        };
        if (request.thread) {
            const auto outcome = request.action == Action::suspend ?
                execution_.suspend(*request.thread) : execution_.resume(*request.thread);
            result_for(static_cast<bool>(outcome), outcome.error, "Thread " + std::to_string(request.thread->tid));
        }
        for (const auto& app : request.apps) {
            const auto name = app.name + " (" + std::to_string(app.pid) + ")";
            if (request.action == Action::end) {
                const auto target = app.identity();
                const auto outcome = end_process(target);
                auto error = end_process_error(outcome);
                if (error == ERROR_ELEVATION_REQUIRED) {
                    DWORD elevated_status{};
                    const auto launch = run_elevated_dashboard_action(L"--end-process-admin " +
                        std::to_wstring(target.pid) + L" " + std::to_wstring(target.creation), elevated_status);
                    if (launch == ERROR_CANCELLED) {
                        result_for(false, ERROR_CANCELLED, name, "Administrator approval was canceled");
                        continue;
                    }
                    if (launch) {
                        result_for(false, launch, name);
                        continue;
                    }
                    error = elevated_status;
                }
                const char* reason = outcome.status == EndProcessStatus::critical_process ? "Windows critical process" :
                    outcome.status == EndProcessStatus::protected_process ? "Windows protected process" :
                    error == ERROR_ACCESS_DISABLED_BY_POLICY ? "Windows critical or protected process" :
                    error == ERROR_NOT_FOUND ? "Process exited or its identity changed" : nullptr;
                result_for(!error, error, name, reason);
            } else {
                const auto outcome = request.action == Action::suspend ?
                    execution_.suspend(app.identity()) : execution_.resume(app.identity());
                result_for(static_cast<bool>(outcome), outcome.error, name);
            }
        }
        const char* text = request.action == Action::end ? "End requests accepted" :
            request.action == Action::suspend ? "Suspended" : "Resumed";
        auto notice = text + std::string(" - ") + std::to_string(done);
        if (failed) notice += ", failed " + std::to_string(failed) + "\n" + errors;
        return notice;
    }

    struct WatchedApp {
        WatchTarget target;
        std::string label, legend;
        std::size_t color;
        std::int64_t start{};
    };

    static void heat_cell(double strength) {
        if (std::isfinite(strength) && strength > 0) {
            ImGui::TableSetBgColor(ImGuiTableBgTarget_CellBg,
                ImGui::ColorConvertFloat4ToU32(ImVec4(.15f,.63f,.60f,
                    static_cast<float>(std::clamp(strength, .025, 1.) * .14))));
        }
    }

    static double transfer_reading(int view, double first, double second) {
        if (view == 1) return first;
        if (view == 2) return second;
        return first + second;
    }

    double process_reading(const ProcessPoint& point, bool memory_mib) const {
        switch (selected_) {
        case 0: return point.cpu;
        case 1: return memory_mib ? point.memory : point.memory / 1024.;
        case 2: return disk_view_ == 3 ? point.io : transfer_reading(disk_view_, point.disk_read, point.disk_write);
        default: return transfer_reading(network_view_, point.rx, point.tx) * (1024. * 8 / 1'000'000.);
        }
    }

    void publish_watches() {
        auto selection = std::make_shared<std::vector<WatchRequest>>();
        for (const auto& app : watched_) selection->push_back({app.target, app.start});
        requested_.store(std::move(selection));
    }

    void toggle_watch(const App& app, bool checked, bool group = false) {
        const auto identity = app.identity();
        const WatchTarget target{identity, group};
        if (checked && watched_.size() < watch_limit && identity.creation &&
            std::ranges::find(watched_, target, &WatchedApp::target) == watched_.end()) {
            std::array<bool, watch_limit> used{};
            for (const auto& entry : watched_) used[entry.color] = true;
            const auto color = static_cast<std::size_t>(std::ranges::find(used, false) - used.begin());
            const auto pid = std::to_string(app.pid);
            auto display = group ? std::string(group_label(app)) + " group" : app.name;
            std::ranges::replace(display, '#', ' ');
            const auto name = display + " (" + pid + ")";
            LARGE_INTEGER started{};
            QueryPerformanceCounter(&started);
            watched_.push_back({target, name, name + "###" + pid + "-" + std::to_string(identity.creation) +
                                (group ? "-group" : ""),
                                color, started.QuadPart});
        } else if (!checked) {
            std::erase_if(watched_, [&](const auto& entry) { return entry.target == target; });
        }
        publish_watches();
    }

    void watch_menu_item(const App& app, bool group = false) {
        const WatchTarget target{app.identity(), group};
        const bool watching = std::ranges::find(watched_, target, &WatchedApp::target) != watched_.end();
        const bool available = app.creation && (watching || watched_.size() < watch_limit);
        const char* action = group ? (watching ? "Unwatch group" : "Watch group") : (watching ? "Unwatch" : "Watch");
        if (ImGui::MenuItem(action, nullptr, false, available)) toggle_watch(app, !watching, group);
    }

    void confirm_action() {
        if (confirm_requested_) {
            ImGui::OpenPopup("Confirm action");
            confirm_requested_ = false;
        }
        if (!ImGui::BeginPopupModal("Confirm action", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return;
        if (pending_) {
            const auto& request = *pending_;
            const bool elevated = request.action == Action::end_elevated;
            const bool ending = request.action == Action::end || elevated;
            const char* verb = ending ? "End" : "Suspend";
            if (request.thread) ImGui::Text("%s thread %lu?", verb, static_cast<unsigned long>(request.thread->tid));
            else if (!request.group_name.empty()) ImGui::Text("%s %s group (%zu processes)?", verb,
                request.group_name.c_str(), request.apps.size());
            else if (request.apps.size() == 1) {
                const auto& app = request.apps.front();
                ImGui::Text("%s %s (PID %lu)?", verb, app.name.c_str(), static_cast<unsigned long>(app.pid));
            } else ImGui::Text("%s %zu selected processes?", verb, request.apps.size());
            ImGui::TextDisabled(ending ? "Unsaved work may be lost." : "A suspended thread can hold locks and stall other work.");
            if (elevated) ImGui::TextDisabled("Windows will ask for administrator approval.");
            ImGui::Spacing();
            if (ImGui::Button("Cancel", ImVec2(108, 0))) {
                pending_.reset();
                ImGui::CloseCurrentPopup();
            }
            ImGui::SetItemDefaultFocus();
            ImGui::SameLine();
            if (ImGui::Button(verb, ImVec2(108, 0)) && pending_) {
                start_action(std::move(*pending_));
                pending_.reset();
                ImGui::CloseCurrentPopup();
            }
        }
        ImGui::EndPopup();
    }

    void draw_process_details(const PerformanceSnapshot* snapshot) {
        if (process_network_open_) {
            if (ImGui::Button("Back to process details")) { process_network_open_ = false; return; }
            const auto& app = *detail_app_;
            ImGui::SameLine();
            if (ImGui::Button("Live packets...")) packet_target_ = PacketTarget{app.identity(), app.name};
            ImGui::Text("%s  |  PID %lu", app.name.c_str(), static_cast<unsigned long>(app.pid));
            const bool available = snapshot && std::ranges::any_of(snapshot->apps, [&](const App& current) {
                return current.identity() == app.identity();
            });
            process_network_.draw(available ? ui_network_ : nullptr,
                [&](std::uint32_t, std::int64_t, const std::string&) {
                    packet_target_ = PacketTarget{app.identity(), app.name};
                }, ProcessNetworkScope{app.identity(), app.first_observed});
            return;
        }
        if (ImGui::Button("Back to processes")) { close_details(); return; }
        const auto& app = *detail_app_;
        ImGui::SameLine();
        if (ImGui::Button("Actions")) ImGui::OpenPopup("##detail-actions");
        if (ImGui::BeginPopup("##detail-actions")) {
            watch_menu_item(app);
            execution_menu(actionable(app) ? std::vector<App>{app} : std::vector<App>{});
            ImGui::EndPopup();
        }
        ImGui::SameLine();
        bool watching = std::ranges::find(watched_, WatchTarget{app.identity()}, &WatchedApp::target) != watched_.end();
        ImGui::BeginDisabled(!app.creation || (!watching && watched_.size() == watch_limit));
        if (ImGui::Checkbox("Watch on Performance", &watching)) toggle_watch(app, watching);
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(!app.creation);
        if (ImGui::Button("Network")) process_network_open_ = true;
        ImGui::SameLine();
        if (ImGui::Button("Live packets...")) packet_target_ = PacketTarget{app.identity(), app.name};
        ImGui::EndDisabled();
        ImGui::Spacing();
        if (icons_) { icons_->draw(app.path); ImGui::SameLine(); }
        heading(app.name.c_str(), 1.65f);
        if (app.role && *app.role) ImGui::TextDisabled("PID %lu  |  %s", static_cast<unsigned long>(app.pid), app.role);
        else ImGui::TextDisabled("PID %lu", static_cast<unsigned long>(app.pid));
        if (!app.path.empty()) ImGui::TextWrapped("%s", utf8(app.path).c_str());
        if (!notice_.empty()) ImGui::TextWrapped("%s", notice_.c_str());
        if (!app.creation) {
            ImGui::TextDisabled("Windows did not make this process instance available.");
            return;
        }
        if (!snapshot || snapshot->detail.target.identity != app.identity()) {
            ImGui::TextDisabled("Reading process metrics and threads...");
            return;
        }
        const auto& detail = snapshot->detail;
        if (!detail.visible) ImGui::TextDisabled("This process instance is no longer available.");
        const auto latest = detail.points.empty() || !detail.visible ? ProcessPoint{0., missing, missing} : detail.points.back();
        if (ImGui::BeginTable("ProcessMetrics", 4, ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_SizingStretchSame)) {
            ImGui::TableNextColumn();
            heading("CPU and memory", 1.10f);
            ImGui::Text("CPU  %s", value(latest.cpu, "%").c_str());
            ImGui::Text("Working set  %s", value(latest.memory, "MiB").c_str());
            ImGui::TableNextColumn();
            heading("Physical disk", 1.10f);
            ImGui::Text("Read  %s", value(latest.disk_read, "MiB/s").c_str());
            ImGui::Text("Write  %s", value(latest.disk_write, "MiB/s").c_str());
            ImGui::TableNextColumn();
            heading("Disk IOPS", 1.10f);
            ImGui::Text("Read  %s", value(latest.read_iops, "ops/s").c_str());
            ImGui::Text("Write  %s", value(latest.write_iops, "ops/s").c_str());
            ImGui::TableNextColumn();
            heading("TCP/UDP traffic", 1.10f);
            ImGui::Text("Received  %s", value(latest.rx, "KiB/s").c_str());
            ImGui::Text("Sent  %s", value(latest.tx, "KiB/s").c_str());
            ImGui::EndTable();
        }
        ImGui::TextDisabled("Disk rates use observed ETW records; process network uses driver counters.");
        if (ui_network_ && (ui_network_->trace.events_lost || ui_network_->trace.buffers_lost ||
                            ui_network_->trace.live_delivery_lost))
            ImGui::TextDisabled("This capture reported loss. Transfer rates may be partial.");
        draw_process_history(detail);
        draw_threads(*snapshot, app);
    }

    void draw_process_history(const ProcessHistory& detail) {
        struct Series {
            const char* title;
            const char* unit;
            const char* first;
            double ProcessPoint::*reading;
            const char* second{};
            double ProcessPoint::*comparison{};
        };
        constexpr Series series[] = {
            {"CPU", "%", "CPU", &ProcessPoint::cpu},
            {"Memory", "MiB", "Working set", &ProcessPoint::memory},
            {"Disk throughput", "MiB/s", "Read", &ProcessPoint::disk_read, "Write", &ProcessPoint::disk_write},
            {"Disk IOPS", "ops/s", "Read", &ProcessPoint::read_iops, "Write", &ProcessPoint::write_iops},
            {"Network", "KiB/s", "Received", &ProcessPoint::rx, "Sent", &ProcessPoint::tx},
            {"All process I/O", "MiB/s", "Read and write", &ProcessPoint::io},
        };
        if (!ImGui::BeginTabBar("ProcessHistory")) return;
        for (const auto& plot : series) {
            if (!ImGui::BeginTabItem(plot.title)) continue;
            if (!detail.points.empty()) {
                std::array<double, history_limit> time{}, first{}, second{};
                int count{};
                double peak = .01;
                for (const auto& point : detail.points) {
                    time[count] = point.seconds - detail.points.back().seconds;
                    first[count] = point.*plot.reading;
                    second[count] = plot.comparison ? point.*plot.comparison : missing;
                    peak = std::max({peak, first[count], second[count]});
                    ++count;
                }
                const float height = std::clamp(ImGui::GetContentRegionAvail().y * .42f, 115.f, 230.f);
                if (ImPlot::BeginPlot("##process-history", ImVec2(-1, height), ImPlotFlags_NoMenus | ImPlotFlags_NoBoxSelect)) {
                    ImPlot::SetupAxes(nullptr, plot.unit, ImPlotAxisFlags_Lock, ImPlotAxisFlags_Lock);
                    ImPlot::SetupAxesLimits(-60., 0., 0., plot.reading == &ProcessPoint::cpu ? 100. : peak * 1.1, ImPlotCond_Always);
                    ImPlot::SetupAxisFormat(ImAxis_X1, "%.0f s");
                    ImPlot::SetNextLineStyle(colors[0], 2.f);
                    ImPlot::PlotLine(plot.first, time.data(), first.data(), count);
                    if (plot.second) {
                        ImPlot::SetNextLineStyle(second_color, 2.f);
                        ImPlot::PlotLine(plot.second, time.data(), second.data(), count);
                    }
                    ImPlot::EndPlot();
                }
            }
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }

    void draw_threads(const PerformanceSnapshot& snapshot, const App& app) {
        heading("Threads", 1.20f);
        ImGui::SameLine();
        ImGui::TextDisabled("%zu live · CPU share of one logical processor", snapshot.threads.size());
        if (snapshot.thread_error && snapshot.thread_error != ERROR_NOT_FOUND) {
            ImGui::TextWrapped("%s", utf8(windows_error(snapshot.thread_error)).c_str());
        }
        constexpr auto flags = ImGuiTableFlags_RowBg | ImGuiTableFlags_Sortable | ImGuiTableFlags_ScrollY |
            ImGuiTableFlags_Resizable | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingStretchProp;
        if (ImGui::BeginTable("ProcessThreads", 8, flags, ImVec2(-1, -1))) {
            ImGui::TableSetupColumn("Thread ID", 0, .8f);
            ImGui::TableSetupColumn("Description", 0, 2.0f);
            ImGui::TableSetupColumn("CPU", ImGuiTableColumnFlags_DefaultSort | ImGuiTableColumnFlags_PreferSortDescending, .7f);
            ImGui::TableSetupColumn("Kernel", ImGuiTableColumnFlags_PreferSortDescending, .8f);
            ImGui::TableSetupColumn("User", ImGuiTableColumnFlags_PreferSortDescending, .8f);
            ImGui::TableSetupColumn("Cycles", ImGuiTableColumnFlags_PreferSortDescending, 1.f);
            ImGui::TableSetupColumn("Base priority", 0, 1.f);
            ImGui::TableSetupColumn("Status", ImGuiTableColumnFlags_NoSort, 1.1f);
            ImGui::TableSetupScrollFreeze(0, 1);
            ImGui::TableHeadersRow();
            std::vector<const ThreadSample*> rows;
            for (const auto& row : snapshot.threads) rows.push_back(&row);
            const auto* sort = ImGui::TableGetSortSpecs();
            const auto index = sort && sort->SpecsCount ? sort->Specs[0].ColumnIndex : 2;
            const bool ascending = sort && sort->SpecsCount && sort->Specs[0].SortDirection == ImGuiSortDirection_Ascending;
            std::ranges::sort(rows, [&](const ThreadSample* a, const ThreadSample* b) {
                if (index == 1 && a->name != b->name) return ascending ? a->name < b->name : a->name > b->name;
                const auto numeric = [index](const ThreadSample* row) -> double {
                    switch (index) {
                    case 2: return row->cpu;
                    case 3: return row->creation ? static_cast<double>(row->kernel) : missing;
                    case 4: return row->creation ? static_cast<double>(row->user) : missing;
                    case 5: return row->cycles_known ? static_cast<double>(row->cycles) : missing;
                    case 6: return row->base_priority;
                    default: return row->tid;
                    }
                };
                const auto left = numeric(a), right = numeric(b);
                if (std::isfinite(left) != std::isfinite(right)) return std::isfinite(left);
                if (std::isfinite(left) && left != right) return ascending ? left < right : left > right;
                return a->tid < b->tid;
            });
            ImGuiListClipper clipper;
            clipper.Begin(static_cast<int>(rows.size()));
            while (clipper.Step()) for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
                const auto& row = *rows[i];
                const ThreadIdentity identity{app.identity(), row.tid, row.creation};
                const bool held = row.creation && !action_busy_.load() && execution_.owns_suspend(identity);
                ImGui::PushID(static_cast<int>(row.tid));
                ImGui::PushID(std::to_string(row.creation).c_str());
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                if (ImGui::Selectable(std::to_string(row.tid).c_str(), selected_thread_ == identity,
                                      ImGuiSelectableFlags_SpanAllColumns)) selected_thread_ = identity;
                if (ImGui::BeginPopupContextItem("##thread-actions", ImGuiPopupFlags_MouseButtonRight)) {
                    const bool busy = action_busy_.load();
                    if (ImGui::MenuItem("Suspend thread...", nullptr, false,
                        !busy && actionable(app) && identity.creation_time && !held))
                        queue_action({Action::suspend, {}, identity});
                    if (ImGui::MenuItem("Resume thread", nullptr, false, held))
                        queue_action({Action::resume, {}, identity});
                    ImGui::EndPopup();
                }
                ImGui::TableNextColumn();
                if (row.name.empty()) ImGui::TextDisabled(row.creation ? "Unnamed" : "Unavailable");
                else ImGui::TextUnformatted(row.name.c_str());
                ImGui::TableNextColumn(); ImGui::TextUnformatted(value(row.cpu, "%").c_str());
                ImGui::TableNextColumn(); ImGui::TextUnformatted(value(row.creation ? row.kernel / 10000. : missing, "ms").c_str());
                ImGui::TableNextColumn(); ImGui::TextUnformatted(value(row.creation ? row.user / 10000. : missing, "ms").c_str());
                ImGui::TableNextColumn();
                if (row.cycles_known) ImGui::Text("%llu", static_cast<unsigned long long>(row.cycles));
                else ImGui::TextDisabled("Unavailable");
                ImGui::TableNextColumn(); ImGui::Text("%ld", row.base_priority);
                ImGui::TableNextColumn();
                ImGui::TextDisabled("%s", held ? "Suspended by TITAN" : row.creation ? "Observed" : "Query restricted");
                ImGui::PopID();
                ImGui::PopID();
            }
            ImGui::EndTable();
        }
    }

    struct WatchedRates {
        double rx{missing}, tx{missing};
        double disk_read{missing}, disk_write{missing}, read_iops{missing}, write_iops{missing};
    };

    static bool has_transfer_source(const Snapshot* source) {
        return source && !source->status && !source->finished && source->trace.clock_type == 1 &&
            source->trace.clock_frequency > 0 && source->trace.origin > 0;
    }

    static double transfer_start(const Snapshot& source, double end, double retained_from, std::int64_t observed) {
        const auto first = static_cast<double>(observed - source.trace.origin) /
            static_cast<double>(source.trace.clock_frequency);
        return std::max({end - 5., retained_from, first});
    }

    void sample_driver_network(PerformanceSnapshot& snapshot) {
        std::vector<DriverNetwork> current;
        DWORD error{};
        if (!read_network_snapshot(current, error)) {
            network_counters_.clear();
            return;
        }
        const auto now = Clock::now();
        const double elapsed = network_sample_time_ == Clock::time_point{} ?
            0. : std::chrono::duration<double>(now - network_sample_time_).count();
        std::unordered_map<DWORD, DriverNetwork> next;
        next.reserve(current.size());
        for (const auto& entry : current) next.emplace(entry.pid, entry);
        if (elapsed > 0.) {
            for (auto& app : snapshot.apps) {
                const auto found = next.find(app.pid);
                const auto old = network_counters_.find(app.pid);
                if (found == next.end() || old == network_counters_.end() ||
                    found->second.incoming < old->second.incoming ||
                    found->second.outgoing < old->second.outgoing) continue;
                app.rx = static_cast<double>(found->second.incoming - old->second.incoming) / (1024. * elapsed);
                app.tx = static_cast<double>(found->second.outgoing - old->second.outgoing) / (1024. * elapsed);
            }
        }
        network_counters_ = std::move(next);
        network_sample_time_ = now;
    }

    static void sample_app_network(PerformanceSnapshot& snapshot, const Snapshot* source) {
        if (!snapshot.process_snapshot || !has_transfer_source(source)) return;
        // A busy trace can retain only part of its last second. Use the actual
        // trace endpoint so that interval can still provide a reading.
        const auto end = source->last;
        struct Traffic {
            App& app;
            double start;
            double incoming{}, outgoing{};
        };
        std::unordered_map<DWORD, Traffic> traffic;
        traffic.reserve(snapshot.apps.size());
        for (auto& app : snapshot.apps) {
            if (!app.first_observed) continue;
            const auto start = transfer_start(*source, end, source->network_retained_from, app.first_observed);
            if (end - start >= .25) traffic.try_emplace(app.pid, app, start);
        }
        for (const auto& point : source->network) {
            const auto found = traffic.find(point.pid);
            if (found == traffic.end()) continue;
            auto& item = found->second;
            if (point.raw >= item.app.first_observed && point.seconds >= item.start && point.seconds <= end)
                (point.incoming ? item.incoming : item.outgoing) += static_cast<double>(point.bytes);
        }
        for (auto& [pid, item] : traffic) {
            const auto elapsed = (end - item.start) * 1024.;
            item.app.rx = item.incoming / elapsed;
            item.app.tx = item.outgoing / elapsed;
        }
    }

    static WatchedRates observed_rates(const Snapshot* source, std::int64_t start, const auto& includes) {
        if (!has_transfer_source(source) || !start) return {};
        const double end = std::floor(source->last);
        const auto disk_start = transfer_start(*source, end, source->process_disk_retained_from, start);
        const auto net_start = transfer_start(*source, end, source->network_retained_from, start);
        const auto belongs = [&](const auto& point, double since) {
            return point.seconds >= since && point.seconds < end &&
                point.raw >= start && includes(point.pid, point.raw);
        };
        WatchedRates rates;
        if (end - disk_start >= 1.) {
            double read{}, write{}, reads{}, writes{};
            for (const auto& point : source->process_disks) {
                if (!belongs(point, disk_start)) continue;
                (point.write ? write : read) += static_cast<double>(point.bytes);
                (point.write ? writes : reads) += 1.;
            }
            const auto time = end - disk_start;
            rates.disk_read = read / (mib * time);
            rates.disk_write = write / (mib * time);
            rates.read_iops = reads / time;
            rates.write_iops = writes / time;
        }
        if (end - net_start >= 1.) {
            double rx{}, tx{};
            for (const auto& point : source->network)
                if (belongs(point, net_start)) (point.incoming ? rx : tx) += static_cast<double>(point.bytes);
            rates.rx = rx / (1024. * (end - net_start));
            rates.tx = tx / (1024. * (end - net_start));
        }
        return rates;
    }

    static WatchedRates observed_rates(const Snapshot* source, const WatchRequest& watch) {
        return observed_rates(source, watch.start, [&](DWORD pid, std::int64_t) {
            return pid == watch.target.identity.pid;
        });
    }

    void sample_watches(PerformanceSnapshot& snapshot, std::vector<ProcessHistory>& histories, const Snapshot* source) {
        static_cast<void>(source);
        const auto wanted = requested_.load();
        if (!wanted || wanted->empty()) { histories.clear(); return; }
        std::erase_if(histories, [&](const auto& history) {
            return std::ranges::find(*wanted, history.target, &WatchRequest::target) == wanted->end();
        });
        for (const auto& watch : *wanted) {
            const auto target = watch.target;
            auto track = std::ranges::find(histories, target, &ProcessHistory::target);
            if (track == histories.end()) track = histories.insert(histories.end(), ProcessHistory{target, {}, false});
            const auto found = std::ranges::find(snapshot.apps, target.identity, &App::identity);
            track->visible = snapshot.process_snapshot && found != snapshot.apps.end();
            ProcessReadings readings;
            if (track->visible && target.group) {
                for (const auto& app : snapshot.apps) {
                    if (app.group_root != target.identity) continue;
                    add_readings(readings, app);
                }
            } else if (track->visible) {
                readings = *found;
            }
            track->points.push_back({snapshot.samples.back().seconds,
                readings.cpu, readings.memory, readings.io, readings.rx, readings.tx,
                readings.disk_read, readings.disk_write});
            if (track->points.size() > history_limit) track->points.pop_front();
        }
        snapshot.watched = histories;
    }

    void sample_detail(PerformanceSnapshot& snapshot, ProcessHistory& history,
                       std::vector<ThreadSample>& threads, double interval, const Snapshot* source) {
        const auto request = detail_request_.load();
        if (!request) {
            history = {};
            threads.clear();
            return;
        }
        if (history.target != request->target) {
            history = {request->target, {}, false};
            threads.clear();
        }
        const auto app = std::ranges::find_if(snapshot.apps, [&](const App& row) {
            return row.identity() == request->target.identity;
        });
        history.visible = snapshot.process_snapshot && app != snapshot.apps.end();
        if (history.visible) {
            const auto rates = observed_rates(source, *request);
            history.points.push_back({snapshot.samples.back().seconds, app->cpu, app->memory, app->io,
                app->rx, app->tx, app->disk_read, app->disk_write, rates.read_iops, rates.write_iops});
            if (history.points.size() > history_limit) history.points.pop_front();
            sample_threads(snapshot, request->target.identity, threads, interval);
        }
        snapshot.detail = history;
    }

    void run(std::stop_token stop) noexcept {
        try {
            SystemCounters counters;
            std::unordered_map<DWORD, Timing> prior;
            std::deque<Sample> samples;
            std::vector<ProcessHistory> histories;
            std::future<std::vector<BrowserRole>> browser_roles;
            ProcessHistory detail;
            std::vector<ThreadSample> threads;
            auto last = Clock::now();
            const auto origin = last;
            std::mutex mutex;
            std::condition_variable_any wait;
            std::unique_lock lock(mutex);
            while (!stop.stop_requested()) {
                const auto now = Clock::now();
                const auto interval = std::chrono::duration<double>(now - last).count();
                last = now;
                samples.push_back(counters.sample(std::chrono::duration<double>(now - origin).count(), interval));
                if (samples.size() > history_limit) samples.pop_front();
                auto result = std::make_shared<PerformanceSnapshot>();
                result->cores = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
                result->samples = samples;
                const auto source = network_source_.load();
                result->process_snapshot = process_activity(*result, prior, interval);
                if (result->process_snapshot) {
                    identify_process_groups(result->apps);
                    sample_browser_roles(*result, prior, browser_roles);
                    sample_driver_network(*result);
                }
                sample_watches(*result, histories, source.get());
                sample_detail(*result, detail, threads, interval, source.get());
                snapshot_.store(std::move(result));
                wait.wait_until(lock, stop, now + std::chrono::seconds(1), [] { return false; });
            }
        } catch (...) {
            snapshot_.store({});
        }
    }

    std::atomic<std::shared_ptr<const PerformanceSnapshot>> snapshot_;
    std::atomic<std::shared_ptr<const std::vector<WatchRequest>>> requested_;
    std::atomic<std::shared_ptr<const WatchRequest>> detail_request_;
    std::atomic<std::shared_ptr<const Snapshot>> network_source_;
    std::unordered_map<DWORD, DriverNetwork> network_counters_;
    Clock::time_point network_sample_time_{};
    std::shared_ptr<const Snapshot> ui_network_;
    std::shared_ptr<const PerformanceSnapshot> activity_snapshot_;
    std::vector<ProcessGroup> process_groups_;
    std::vector<ProcessRow> process_rows_;
    std::vector<ProcessIdentity> expanded_process_groups_;
    std::vector<const App*> visible_;
    std::array<char, 128> search_{};
    std::string search_changed_;
    std::vector<WatchedApp> watched_;
    std::vector<std::uint32_t> startup_watches_;
    std::unique_ptr<ProcessIcons> icons_;
    ExecutionActions execution_;
    std::vector<ProcessIdentity> selection_;
    std::optional<ProcessIdentity> selection_anchor_;
    std::optional<ProcessIdentity> last_clicked_process_;
    std::optional<App> detail_app_;
    NetworkActivity process_network_;
    std::optional<PacketTarget> packet_target_;
    std::optional<ThreadIdentity> selected_thread_;
    std::optional<ActionRequest> pending_;
    bool group_processes_{true}, select_all_{}, confirm_requested_{}, process_network_open_{};
    std::optional<std::uint32_t> focused_pid_, previous_focus_, inspect_pid_;
    bool inspect_packets_{};
    std::string notice_;
    bool show_total_{true};
    int selected_{};
    int disk_view_{}, network_view_{};
    std::atomic_bool action_busy_{};
    std::atomic<std::shared_ptr<const std::string>> action_result_;
    const std::shared_ptr<const std::string> action_failure_ =
        std::make_shared<const std::string>("TITAN could not complete the action batch.");
    std::jthread action_worker_;
    std::jthread worker_;
};

Performance::Performance() : impl_(std::make_unique<Impl>()) {}
Performance::~Performance() = default;
void Performance::set_device(ID3D11Device* device) { impl_->set_device(device); }
void Performance::inspect(std::uint32_t pid, bool live_packets) { impl_->inspect(pid, live_packets); }
bool Performance::detail_ready() const { return impl_->detail_ready(); }
bool Performance::detail_transfers_ready() const { return impl_->detail_transfers_ready(); }
void Performance::draw_overview(std::span<const DiskRate> disk_rates, bool disk_loss, bool disk_capture) {
    impl_->overview(disk_rates, disk_loss, disk_capture);
}
bool Performance::draw_activity() { return impl_->activity(); }
std::optional<PacketTarget> Performance::take_packet_target() { return impl_->take_packet_target(); }
void Performance::find_process(std::uint32_t pid) { impl_->find_process(pid); }
void Performance::show_disk() { impl_->show_disk(); }
void Performance::set_network_source(std::shared_ptr<const Snapshot> source) { impl_->set_network_source(std::move(source)); }
void Performance::request_watch(std::uint32_t pid) { impl_->request_watch(pid); }
bool Performance::ready() const { return impl_->ready(); }
std::size_t Performance::ready_watches() const { return impl_->ready_watches(); }
bool Performance::watched_transfers_ready() const { return impl_->watched_transfers_ready(); }
}

