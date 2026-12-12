#include "Collector/Trace.hpp"
#include "SDK/TitanInstrumentation.hpp"
#include "Shared/DriverForward.hpp"
#include "Shared/Utf.hpp"
#include "Service/LivePipe.hpp"
#include "Service/PacketBroker.hpp"
#include <evntrace.h>
#include <psapi.h>
#include <sddl.h>
#include <array>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cwchar>
#include <filesystem>
#include <thread>

namespace {
constexpr wchar_t service_name[] = L"TitanService";
constexpr wchar_t trace_name[] = L"TITAN-KernelObservatory-Service";
constexpr GUID trace_guid{0x85e9e467,0xab9d,0x443d,{0xa6,0xc0,0x36,0x37,0x0d,0xcb,0x19,0xe5}};
SERVICE_STATUS_HANDLE status_handle{};
HANDLE stop_event{};

void status(DWORD state, DWORD error = ERROR_SUCCESS, DWORD hint = 0) {
    SERVICE_STATUS value{};
    value.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    value.dwCurrentState = state;
    value.dwWin32ExitCode = error;
    value.dwWaitHint = hint;
    if (state == SERVICE_RUNNING) value.dwControlsAccepted = SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN;
    if (hint) value.dwCheckPoint = 1;
    SetServiceStatus(status_handle, &value);
}

DWORD WINAPI control(DWORD code, DWORD, LPVOID, LPVOID) {
    if (code == SERVICE_CONTROL_STOP || code == SERVICE_CONTROL_SHUTDOWN) {
        SetEvent(stop_event);
        return NO_ERROR;
    }
    return code == SERVICE_CONTROL_INTERROGATE ? NO_ERROR : ERROR_CALL_NOT_IMPLEMENTED;
}

std::wstring recording_path() {
    wchar_t system[MAX_PATH]{};
    const auto length = GetSystemDirectoryW(system, MAX_PATH);
    if (!length || length >= MAX_PATH) return {};
    std::wstring dir(system, length);
    dir += L"\\LogFiles\\Titan";
    PSECURITY_DESCRIPTOR descriptor{};
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
            L"D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)", SDDL_REVISION_1, &descriptor, nullptr)) return {};
    SECURITY_ATTRIBUTES security{sizeof(security), descriptor, FALSE};
    const auto created = CreateDirectoryW(dir.c_str(), &security);
    const auto error = created ? ERROR_SUCCESS : GetLastError();
    LocalFree(descriptor);
    if (!created && error != ERROR_ALREADY_EXISTS) return {};
    const auto attrs = GetFileAttributesW(dir.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES || !(attrs & FILE_ATTRIBUTE_DIRECTORY) ||
        (attrs & FILE_ATTRIBUTE_REPARSE_POINT)) return {};
    return dir + L"\\current.etl";
}

DWORD recover_session(const std::wstring& recording) {
    struct Query {
        EVENT_TRACE_PROPERTIES props{};
        wchar_t name[128]{};
        wchar_t path[1024]{};
    } query;
    auto& p = query.props;
    p.Wnode.BufferSize = sizeof(query);
    p.LoggerNameOffset = offsetof(Query, name);
    p.LogFileNameOffset = offsetof(Query, path);
    const auto status = ControlTraceW(0, trace_name, &p, EVENT_TRACE_CONTROL_QUERY);
    if (status == ERROR_WMI_INSTANCE_NOT_FOUND) return ERROR_SUCCESS;
    if (status != ERROR_SUCCESS) return status;
    if (p.Wnode.Guid != trace_guid || !std::wmemchr(query.path, 0, std::size(query.path)) ||
        _wcsicmp(query.path, recording.c_str()) != 0) return ERROR_ALREADY_EXISTS;
    return ControlTraceW(0, trace_name, &p, EVENT_TRACE_CONTROL_STOP);
}

bool regular_or_missing(const std::wstring& file) {
    const auto attributes = GetFileAttributesW(file.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES) return GetLastError() == ERROR_FILE_NOT_FOUND;
    return !(attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT));
}

class DriverHealth {
public:
    DriverHealth() { EventRegister(&titan::driver_forward_provider, nullptr, nullptr, &registration_); }
    ~DriverHealth() {
        disconnect();
        if (registration_) EventUnregister(registration_);
    }
    void poll(titan::LivePipe& feed) {
        const bool connecting = handle_ == INVALID_HANDLE_VALUE;
        if (handle_ == INVALID_HANDLE_VALUE) {
            handle_ = CreateFileW(TITAN_DRIVER_DEVICE_PATH, GENERIC_READ | GENERIC_WRITE, 0,
                                  nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        }
        TITAN_DRIVER_REQUEST request{0, sizeof(request), 0, 0};
        TITAN_DRIVER_HEALTH response{};
        DWORD bytes = 0;
        if (handle_ == INVALID_HANDLE_VALUE ||
            !DeviceIoControl(handle_, TITAN_IOCTL_QUERY, &request, sizeof(request),
                             &response, sizeof(response), &bytes, nullptr) ||
            bytes != sizeof(response) || response.version != TITAN_DRIVER_VERSION ||
            response.size != sizeof(response)) {
            disconnect();
            TITAN_EVENT("Driver health unavailable");
            return;
        }
        if (connecting) {
            module_query_supported_ = true;
            inventory_due_ = true;
            request.version = TITAN_DRIVER_VERSION;
            request.arg = response.available_mask & (TITAN_MASK_PROCESS | TITAN_MASK_THREAD | TITAN_MASK_IMAGE);
            if (!DeviceIoControl(handle_, TITAN_IOCTL_CONFIGURE, &request, sizeof(request),
                                 nullptr, 0, &bytes, nullptr)) {
                disconnect();
                TITAN_EVENT("Driver category configuration failed");
                return;
            }
            request.arg = 0;
            TITAN_DRIVER_TIMING timing{};
            if (DeviceIoControl(handle_, TITAN_IOCTL_TIMING, &request, sizeof(request),
                    &timing, sizeof(timing), &bytes, nullptr) && bytes == sizeof(timing) &&
                timing.version == TITAN_DRIVER_VERSION && timing.size == sizeof(timing) &&
                timing.qpc_frequency == response.qpc_frequency && timing.ready_qpc >= timing.entry_qpc &&
                timing.ready_qpc <= response.qpc_now) {
                TITAN_COUNTER("Monitor driver entry QPC", timing.entry_qpc);
                TITAN_COUNTER("Monitor driver ready QPC", timing.ready_qpc);
                TITAN_COUNTER("Monitor driver initialization ticks", timing.ready_qpc - timing.entry_qpc);
                TITAN_COUNTER("Monitor lifecycle buffer bytes", timing.lifecycle_buffer_bytes);
            }
        }
        inventory_due_ |= feed.take_inventory_request();
        const auto now = GetTickCount64();
        if (module_query_supported_ && now >= next_inventory_ && (inventory_due_ || now >= refresh_inventory_)) {
            next_inventory_ = now + 5000;
            if (inventory(feed, response.qpc_now, response.qpc_frequency)) {
                refresh_inventory_ = now + 30000;
                inventory_due_ = false;
            }
        }
        TITAN_COUNTER("Driver available category mask", response.available_mask);
        TITAN_COUNTER("Driver queued records", response.queued);
        TITAN_COUNTER("Driver queue capacity", response.capacity);
        TITAN_COUNTER("Driver full drops", response.dropped_full);
        TITAN_COUNTER("Driver contention drops", response.dropped_busy);
        for (unsigned batch = 0; batch < 32; ++batch) {
            if (!read_batch()) break;
        }
    }
private:
    struct Batch {
        TITAN_DRIVER_BATCH header;
        std::array<TITAN_DRIVER_EVENT, TITAN_DRIVER_MAX_BATCH> events;
    };

    struct ModuleBatch {
        TITAN_DRIVER_MODULES header;
        std::array<TITAN_DRIVER_MODULE, TITAN_DRIVER_MODULE_LIMIT> entries;
    };

    bool inventory(titan::LivePipe& feed, std::uint64_t prior_qpc, std::uint64_t frequency) {
        if (!module_batch_) module_batch_ = std::make_unique<ModuleBatch>();
        static_assert(offsetof(ModuleBatch, entries) == sizeof(TITAN_DRIVER_MODULES));
        TITAN_DRIVER_REQUEST request{TITAN_DRIVER_VERSION, sizeof(request), TITAN_DRIVER_MODULE_LIMIT, 0};
        DWORD received{};
        if (!DeviceIoControl(handle_, TITAN_IOCTL_MODULES, &request, sizeof(request),
                module_batch_.get(), sizeof(ModuleBatch), &received, nullptr)) {
            const auto code = GetLastError();
            if (code == ERROR_INVALID_FUNCTION || code == ERROR_NOT_SUPPORTED) module_query_supported_ = false;
            TITAN_COUNTER("Monitor module snapshot status", code);
            return false;
        }
        const auto& header = module_batch_->header;
        if (received < sizeof(header) || header.version != TITAN_DRIVER_VERSION || header.size != sizeof(header) ||
            header.entry_size != sizeof(TITAN_DRIVER_MODULE) || header.count > TITAN_DRIVER_MODULE_LIMIT ||
            received != sizeof(header) + header.count * header.entry_size || header.first_qpc < prior_qpc ||
            header.last_qpc < header.first_qpc || header.last_qpc > INT64_MAX ||
            !frequency || header.last_qpc - header.first_qpc > frequency) return false;
        std::vector<titan::Event> images;
        images.reserve(header.count);
        for (std::uint32_t index = 0; index < header.count; ++index) {
            const auto& entry = module_batch_->entries[index];
            // A shrinking kernel list may leave zeroed records in the returned capacity.
            if (!entry.base && !entry.image_size && !entry.path_bytes) continue;
            if (!entry.base || !entry.image_size || !entry.path_bytes || entry.reserved ||
                entry.path_bytes > sizeof(entry.path) || entry.image_size - 1 > UINT64_MAX - entry.base) return false;
            titan::Event image;
            image.kind = titan::Kind::image_load;
            image.pid = 0;
            image.rundown = true;
            image.has_value = true;
            image.value = entry.image_size;
            image.address = entry.base;
            image.name = titan::ansi_utf8({entry.path, entry.path_bytes});
            if (image.name.empty()) return false;
            images.push_back(std::move(image));
        }
        if (images.empty()) return false;
        std::ranges::sort(images, {}, &titan::Event::address);
        if (std::ranges::adjacent_find(images, {}, &titan::Event::address) != images.end()) return false;
        feed.submit_modules(static_cast<std::int64_t>(header.last_qpc), std::move(images));
        return true;
    }

    void disconnect() {
        if (handle_ != INVALID_HANDLE_VALUE) CloseHandle(handle_);
        handle_ = INVALID_HANDLE_VALUE;
    }

    bool read_batch() {
        TITAN_DRIVER_REQUEST request{TITAN_DRIVER_VERSION, sizeof(request), TITAN_DRIVER_MAX_BATCH, 0};
        DWORD bytes{};
        auto& h = batch_.header;
        if (!DeviceIoControl(handle_, TITAN_IOCTL_READ, &request, sizeof(request),
                             &batch_, sizeof(batch_), &bytes, nullptr) ||
            bytes < sizeof(h) || h.version != TITAN_DRIVER_VERSION ||
            h.size != sizeof(h) || h.event_size != sizeof(TITAN_DRIVER_EVENT) ||
            h.count > TITAN_DRIVER_MAX_BATCH || bytes != sizeof(h) + h.count * h.event_size) {
            disconnect();
            TITAN_EVENT("Driver returned invalid batch");
            return false;
        }
        for (std::uint32_t i = 0; i < h.count; ++i) {
            auto& record = batch_.events[i];
            if (!titan::valid_driver_event(record) || !registration_) {
                ++forward_failed_;
                continue;
            }
            EVENT_DATA_DESCRIPTOR data{};
            EventDataDescCreate(&data, &record, sizeof(record));
            if (EventWrite(registration_, &titan::driver_forward_descriptor, 1, &data) != ERROR_SUCCESS)
                ++forward_failed_;
        }
        TITAN_COUNTER("Driver forwarding failures", forward_failed_);
        forwarded_bytes_ += bytes;
        TITAN_COUNTER("Driver cumulative batch bytes", forwarded_bytes_);
        return h.count == TITAN_DRIVER_MAX_BATCH;
    }

    HANDLE handle_{INVALID_HANDLE_VALUE};
    REGHANDLE registration_{};
    Batch batch_{};
    std::unique_ptr<ModuleBatch> module_batch_;
    bool module_query_supported_{true}, inventory_due_{true};
    ULONGLONG next_inventory_{}, refresh_inventory_{};
    std::uint64_t forward_failed_{};
    std::uint64_t forwarded_bytes_{};
};

DWORD run_service() {
    titan::TraceOptions options;
    options.recording = recording_path();
    if (options.recording.empty()) return ERROR_PATH_NOT_FOUND;
    options.circular = true;
    options.mode = titan::TraceOptions::Mode::balanced;
    options.interrupt_timing = true;
    options.logger_name = trace_name;
    options.logger_guid = trace_guid;
    const auto recovered = recover_session(options.recording);
    if (recovered != ERROR_SUCCESS) return recovered;
    const auto previous = (std::filesystem::path(options.recording).parent_path() / L"previous.etl").wstring();
    if (!regular_or_missing(options.recording) || !regular_or_missing(previous) ||
        (GetFileAttributesW(options.recording.c_str()) != INVALID_FILE_ATTRIBUTES &&
         !MoveFileExW(options.recording.c_str(), previous.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))) {
        return ERROR_CANNOT_MAKE;
    }
    options.providers.push_back(titan::instrumentation::provider);
    options.providers.push_back(titan::driver_forward_provider);
    std::stop_source stop;
    titan::LivePipe feed;
    titan::PacketBroker packets;
    std::atomic_uint64_t count{};
    status(SERVICE_RUNNING);
    std::jthread monitor([&](std::stop_token abort) {
        try {
        DriverHealth driver;
        while (!abort.stop_requested() && WaitForSingleObject(stop_event, 1000) == WAIT_TIMEOUT) {
            TITAN_COUNTER("Collector delivered events", count.load(std::memory_order_relaxed));
            PROCESS_MEMORY_COUNTERS_EX memory{};
            if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory),
                                     sizeof(memory))) {
                TITAN_COUNTER("Collector private bytes", memory.PrivateUsage);
                TITAN_COUNTER("Collector working set", memory.WorkingSetSize);
            }
            FILETIME creation{}, exit{}, kernel{}, user{};
            if (GetProcessTimes(GetCurrentProcess(), &creation, &exit, &kernel, &user)) {
                const auto ticks = [](FILETIME value) {
                    return (std::uint64_t{value.dwHighDateTime} << 32) | value.dwLowDateTime;
                };
                TITAN_COUNTER("Collector kernel cumulative 100ns", ticks(kernel));
                TITAN_COUNTER("Collector user cumulative 100ns", ticks(user));
            }
            driver.poll(feed);
        }
        } catch (...) {
            TITAN_EVENT("Service monitoring worker failed");
            // Keep the ETW session available until SCM requests shutdown.
            while (!abort.stop_requested() && WaitForSingleObject(stop_event, 1000) == WAIT_TIMEOUT) {}
        }
        stop.request_stop();
    });
    titan::TraceStats stats;
    auto error = titan::run_trace(options, [&](const titan::Event& event) {
        count.fetch_add(1, std::memory_order_relaxed);
        feed.publish(event, stats);
    }, stop.get_token(), stats);
    status(SERVICE_STOP_PENDING, ERROR_SUCCESS, 3000);
    SetEvent(stop_event);
    monitor.join();
    return error;
}

void WINAPI service_main(DWORD, LPWSTR*) {
    stop_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!stop_event) return;
    status_handle = RegisterServiceCtrlHandlerExW(service_name, control, nullptr);
    if (!status_handle) { CloseHandle(stop_event); return; }
    status(SERVICE_START_PENDING, ERROR_SUCCESS, 3000);
    DWORD error{};
    try {
        error = run_service();
    } catch (const std::bad_alloc&) {
        error = ERROR_NOT_ENOUGH_MEMORY;
    } catch (...) {
        error = ERROR_UNHANDLED_EXCEPTION;
    }
    status(SERVICE_STOPPED, error);
    CloseHandle(stop_event);
}
}

int wmain() {
    wchar_t name[] = L"TitanService";
    SERVICE_TABLE_ENTRYW table[]{{name, service_main}, {nullptr, nullptr}};
    if (!StartServiceCtrlDispatcherW(table)) return static_cast<int>(GetLastError());
    return 0;
}

