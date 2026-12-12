#include "Collector/LiveFeed.hpp"
#include "Collector/ETW/Decode.hpp"
#include "Collector/ETW/HardwareSources.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>

namespace titan::live {
namespace {
struct WireEvent {
    std::int64_t raw, related;
    double seconds, duration;
    std::uint32_t pid, tid, cpu, peer;
    std::uint64_t value, image_id, sequence;
    std::int32_t status;
    std::uint32_t flags;
    std::uint16_t group, number, event_id, name_bytes, module_bytes;
    unsigned char kind, opcode, version, wait, thread_state, info;
    GUID provider, activity;
    std::uint32_t module_size, module_rva, module_stamp;
};
static_assert(sizeof(WireEvent) == 144);
constexpr auto max_batch_bytes = batch_limit * (sizeof(WireEvent) + 2 * text_limit);
constexpr std::uint32_t kernel_attribution_flag = 1u << 31;

template<class T>
void append(std::vector<unsigned char>& output, const T& value) {
    const auto* start = reinterpret_cast<const unsigned char*>(&value);
    output.insert(output.end(), start, start + sizeof(value));
}

std::size_t text_bytes(std::string_view value) {
    auto length = (std::min)(value.size(), text_limit);
    while (length < value.size() && length &&
           (static_cast<unsigned char>(value[length]) & 0xC0) == 0x80) --length;
    return length;
}

struct Handle {
    HANDLE value{};
    ~Handle() { if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value); }
};

DWORD verify_server(HANDLE pipe, std::uint32_t& service_pid) {
    ULONG pid{};
    if (!GetNamedPipeServerProcessId(pipe, &pid)) return GetLastError();
    struct ScHandle {
        SC_HANDLE value;
        ~ScHandle() { if (value) CloseServiceHandle(value); }
    } manager{OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT)};
    if (!manager.value) return GetLastError();
    ScHandle service{OpenServiceW(manager.value, L"TitanService", SERVICE_QUERY_STATUS)};
    if (!service.value) return GetLastError();
    SERVICE_STATUS_PROCESS status{};
    DWORD used{};
    if (!QueryServiceStatusEx(service.value, SC_STATUS_PROCESS_INFO, reinterpret_cast<BYTE*>(&status),
                              sizeof(status), &used)) return GetLastError();
    if (status.dwCurrentState != SERVICE_RUNNING || pid != status.dwProcessId) return ERROR_ACCESS_DENIED;
    service_pid = pid;
    return ERROR_SUCCESS;
}

DWORD read_exact(HANDLE pipe, HANDLE wake, HANDLE cancel, void* output, DWORD size) {
    auto* to = static_cast<unsigned char*>(output);
    while (size) {
        ResetEvent(wake);
        OVERLAPPED operation{};
        operation.hEvent = wake;
        DWORD received{};
        if (!ReadFile(pipe, to, size, &received, &operation)) {
            const DWORD error = GetLastError();
            if (error != ERROR_IO_PENDING) return error;
            HANDLE events[]{cancel, wake};
            if (WaitForMultipleObjects(2, events, FALSE, INFINITE) != WAIT_OBJECT_0 + 1) {
                CancelIoEx(pipe, &operation);
                GetOverlappedResult(pipe, &operation, &received, TRUE);
                return ERROR_CANCELLED;
            }
            if (!GetOverlappedResult(pipe, &operation, &received, FALSE)) return GetLastError();
        }
        if (!received) return ERROR_BROKEN_PIPE;
        to += received;
        size -= received;
    }
    return ERROR_SUCCESS;
}
}

std::wstring pipe_name(DWORD session_id) {
    return L"\\\\.\\pipe\\TITAN-Telemetry-v" + std::to_wstring(revision) + L"-" + std::to_wstring(session_id);
}

void encode(std::vector<unsigned char>& output, const Event& event) {
    WireEvent wire{};
    std::memset(&wire, 0, sizeof(wire));
    wire.raw = event.raw;
    wire.related = event.related_raw;
    wire.seconds = event.seconds;
    wire.duration = event.duration_seconds;
    wire.pid = event.pid;
    wire.tid = event.tid;
    wire.cpu = event.cpu;
    wire.peer = event.peer;
    // Image mappings use service-assigned IDs. ETW addresses and stack frames stay within the service.
    wire.image_id = event.address_opaque ? event.address : 0;
    wire.value = event.value;
    wire.sequence = event.source_sequence;
    wire.status = event.source_status;
    wire.flags = event.source_flags;
    if (event.attributed_kernel && (event.kind == Kind::sample || event.kind == Kind::dpc || event.kind == Kind::isr))
        wire.flags |= kernel_attribution_flag;
    wire.group = event.cpu_group;
    wire.number = event.cpu_number;
    wire.event_id = event.id;
    wire.name_bytes = static_cast<std::uint16_t>(text_bytes(event.name));
    wire.module_bytes = static_cast<std::uint16_t>(text_bytes(event.attributed_module));
    // Revision 2 peers can retain a profile interval as an unknown PerfInfo record.
    wire.kind = static_cast<unsigned char>(event.kind == Kind::profile_interval ? Kind::unknown : event.kind);
    wire.opcode = event.opcode;
    wire.version = event.version;
    wire.wait = event.wait_reason;
    wire.thread_state = event.thread_state;
    wire.info = static_cast<unsigned char>(event.rundown | (event.has_value << 1) |
        (event.has_duration << 2) | (event.address_opaque << 3));
    wire.provider = event.provider;
    wire.activity = event.activity;
    if (wire.module_bytes && event.attributed_module_rva < event.attributed_module_size) {
        wire.module_size = event.attributed_module_size;
        wire.module_rva = event.attributed_module_rva;
        wire.module_stamp = event.attributed_module_stamp;
    }
    append(output, wire);
    output.insert(output.end(), event.name.begin(), event.name.begin() + wire.name_bytes);
    output.insert(output.end(), event.attributed_module.begin(), event.attributed_module.begin() + wire.module_bytes);
}

bool decode(std::span<const unsigned char>& buffer, Event& event) {
    WireEvent wire{};
    if (buffer.size() < sizeof(wire)) return false;
    std::memcpy(&wire, buffer.data(), sizeof(wire));
    const auto remaining = buffer.size() - sizeof(wire);
    if (wire.kind > static_cast<unsigned char>(Kind::driver) || wire.name_bytes > text_limit ||
        wire.module_bytes > text_limit || static_cast<unsigned>(wire.name_bytes) + wire.module_bytes > remaining ||
        (wire.info & ~15) || !std::isfinite(wire.seconds) || !std::isfinite(wire.duration) ||
        (wire.module_size && (!wire.module_bytes || wire.module_rva >= wire.module_size)) ||
        (!wire.module_size && (wire.module_rva || wire.module_stamp)) ||
        (wire.image_id && (!(wire.info & 8) ||
            (wire.kind != static_cast<unsigned char>(Kind::image_load) &&
             wire.kind != static_cast<unsigned char>(Kind::image_unload))))) return false;
    buffer = buffer.subspan(sizeof(wire));
    event.raw = wire.raw;
    event.related_raw = wire.related;
    event.seconds = wire.seconds;
    event.duration_seconds = wire.duration;
    event.pid = wire.pid;
    event.tid = wire.tid;
    event.cpu = wire.cpu;
    event.peer = wire.peer;
    event.address = wire.image_id;
    event.address_opaque = (wire.info & 8) != 0;
    event.value = wire.value;
    event.source_sequence = wire.sequence;
    event.source_status = wire.status;
    event.source_flags = wire.flags;
    event.cpu_group = wire.group;
    event.cpu_number = wire.number;
    event.id = wire.event_id;
    event.kind = static_cast<Kind>(wire.kind);
    if (event.kind == Kind::sample || event.kind == Kind::dpc || event.kind == Kind::isr) {
        event.attributed_kernel = (event.source_flags & kernel_attribution_flag) != 0;
        event.source_flags &= ~kernel_attribution_flag;
    }
    event.opcode = wire.opcode;
    event.version = wire.version;
    event.wait_reason = wire.wait;
    event.thread_state = wire.thread_state;
    event.rundown = (wire.info & 1) != 0;
    event.has_value = (wire.info & 2) != 0;
    event.has_duration = (wire.info & 4) != 0;
    event.provider = wire.provider;
    event.activity = wire.activity;
    if (event.kind == Kind::unknown && event.provider == performance_provider && event.version == 2 &&
        event.opcode >= 72 && event.opcode <= 74 && event.has_value)
        event.kind = Kind::profile_interval;
    event.attributed_module_size = wire.module_size;
    event.attributed_module_rva = wire.module_rva;
    event.attributed_module_stamp = wire.module_stamp;
    event.name.assign(reinterpret_cast<const char*>(buffer.data()), wire.name_bytes);
    buffer = buffer.subspan(wire.name_bytes);
    event.attributed_module.assign(reinterpret_cast<const char*>(buffer.data()), wire.module_bytes);
    buffer = buffer.subspan(wire.module_bytes);
    return true;
}

DWORD consume(const std::function<void(const Event&)>& sink, std::stop_token stop, TraceStats& stats) {
    stats = {};
    Handle cancel{CreateEventW(nullptr, TRUE, FALSE, nullptr)}, wake{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    if (!cancel.value || !wake.value) return ERROR_NOT_ENOUGH_MEMORY;
    const std::stop_callback on_stop(stop, [&] { SetEvent(cancel.value); });
    DWORD session{};
    if (!ProcessIdToSessionId(GetCurrentProcessId(), &session)) return GetLastError();
    const auto name = pipe_name(session);
    Handle pipe;
    const auto deadline = GetTickCount64() + 8000;
    DWORD error{};
    do {
        if (stop.stop_requested()) return ERROR_SUCCESS;
        pipe.value = CreateFileW(name.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING,
                                 FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr);
        if (pipe.value != INVALID_HANDLE_VALUE) break;
        error = GetLastError();
        if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PIPE_BUSY) return error;
        if (WaitForSingleObject(cancel.value, 150) == WAIT_OBJECT_0) return ERROR_SUCCESS;
    } while (GetTickCount64() < deadline);
    if (pipe.value == INVALID_HANDLE_VALUE) return error;
    if (const auto trust = verify_server(pipe.value, stats.service_pid); trust) return trust;
    stats.logical_processors = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);

    std::vector<unsigned char> data;
    std::int64_t last_raw{};
    double last_seconds{};
    bool need_interval = true;
    ULONGLONG next_interval_query{};
    while (!stop.stop_requested()) {
        Header header{};
        error = read_exact(pipe.value, wake.value, cancel.value, &header, sizeof(header));
        if (error) return stop.stop_requested() ? ERROR_SUCCESS : error;
        if (header.magic_number != magic || header.version != revision || header.bytes > max_batch_bytes ||
            header.count > batch_limit || header.clock_type != 1 || header.frequency <= 0 ||
            header.origin <= 0 || header.loss_known > 1) return ERROR_INVALID_DATA;

        const auto prior_drops = stats.live_delivery_lost;
        if (header.events_lost > stats.events_lost || header.buffers_lost > stats.buffers_lost) {
            need_interval = true;
            next_interval_query = 0;
        }
        stats.clock_frequency = header.frequency;
        stats.clock_type = header.clock_type;
        stats.origin = header.origin;
        stats.events_lost = header.events_lost;
        stats.buffers_lost = header.buffers_lost;
        stats.loss_known = header.loss_known != 0;
        stats.live_delivery_lost = header.delivery_lost;
        if (header.delivery_lost > prior_drops) {
            Event gap{};
            gap.kind = Kind::loss;
            gap.raw = last_raw ? last_raw : header.origin;
            gap.seconds = last_seconds;
            gap.name = "Live feed dropped records";
            sink(gap);
            need_interval = true;
            next_interval_query = 0;
        }

        data.resize(header.bytes);
        error = read_exact(pipe.value, wake.value, cancel.value, data.data(), header.bytes);
        if (error) return stop.stop_requested() ? ERROR_SUCCESS : error;
        std::span<const unsigned char> bytes(data);
        for (std::uint32_t i = 0; i < header.count; ++i) {
            Event record;
            if (!decode(bytes, record)) return ERROR_INVALID_DATA;
            if (record.kind == Kind::loss) {
                need_interval = true;
                next_interval_query = 0;
            } else if (record.kind == Kind::profile_interval) {
                need_interval = false;
            } else if (need_interval && record.kind == Kind::sample) {
                const auto now = GetTickCount64();
                if (now >= next_interval_query) {
                    next_interval_query = now + 5000;
                    if (const auto interval = query_time_profile_interval()) {
                        Event configuration;
                        configuration.kind = Kind::profile_interval;
                        configuration.raw = record.raw;
                        configuration.seconds = record.seconds;
                        configuration.peer = stats.logical_processors ? stats.logical_processors : unknown_id;
                        configuration.has_value = true;
                        configuration.value = interval;
                        configuration.name = "Windows time-profile interval queried for this live view";
                        sink(configuration);
                        need_interval = false;
                    }
                }
            }
            if (record.raw >= last_raw) {
                last_raw = record.raw;
                last_seconds = record.seconds;
            }
            sink(record);
            ++stats.events;
        }
        if (!bytes.empty()) return ERROR_INVALID_DATA;
    }
    return ERROR_SUCCESS;
}
}

