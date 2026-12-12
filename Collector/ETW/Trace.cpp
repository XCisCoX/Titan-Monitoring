#include "Collector/ETW/Decode.hpp"
#include "Collector/ETW/HardwareSources.hpp"
#include <objbase.h>
#include <algorithm>
#include <cstddef>
#include <cwchar>
#include <limits>
#include <mutex>
#include <queue>

namespace titan {
namespace {
constexpr GUID trace_header_guid{0x68fdd900,0x4a3e,0x11d1,{0x84,0xf4,0x00,0x00,0xf8,0x04,0x64,0xe3}};
constexpr TRACEHANDLE invalid_trace = static_cast<TRACEHANDLE>(-1);
constexpr ULONG system_logger_mode = 0x02000000;  // EVENT_TRACE_SYSTEM_LOGGER_MODE

class ProfilePrivilege {
public:
    DWORD acquire() {
        std::lock_guard lock(mutex_);
        if (users_ == 0) {
            HANDLE token{};
            if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &token))
                return GetLastError();
            TOKEN_PRIVILEGES request{};
            request.PrivilegeCount = 1;
            request.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
            DWORD length{};
            if (!LookupPrivilegeValueW(nullptr, SE_SYSTEM_PROFILE_NAME, &request.Privileges[0].Luid) ||
                !AdjustTokenPrivileges(token, FALSE, &request, sizeof(previous_), &previous_, &length) ||
                GetLastError() != ERROR_SUCCESS) {
                const DWORD error = GetLastError();
                CloseHandle(token);
                return error == ERROR_NOT_ALL_ASSIGNED ? ERROR_PRIVILEGE_NOT_HELD : error;
            }
            token_ = token;
        }
        ++users_;
        acquired_ = true;
        return ERROR_SUCCESS;
    }

    ~ProfilePrivilege() {
        if (!acquired_) return;
        std::lock_guard lock(mutex_);
        if (--users_ == 0) {
            if (previous_.PrivilegeCount) AdjustTokenPrivileges(token_, FALSE, &previous_, 0, nullptr, nullptr);
            CloseHandle(token_);
            token_ = nullptr;
        }
    }

    ProfilePrivilege() = default;
    ProfilePrivilege(const ProfilePrivilege&) = delete;
    ProfilePrivilege& operator=(const ProfilePrivilege&) = delete;

private:
    inline static std::mutex mutex_;
    inline static HANDLE token_{};
    inline static TOKEN_PRIVILEGES previous_{};
    inline static unsigned users_{};
    bool acquired_{};
};

struct Properties {
    EVENT_TRACE_PROPERTIES props{};
    wchar_t logger[128]{};
    wchar_t path[1024]{};

    Properties() {
        props.Wnode.BufferSize = sizeof(*this);
        props.LoggerNameOffset = offsetof(Properties, logger);
        props.LogFileNameOffset = offsetof(Properties, path);
    }
};

struct Session {
    TRACEHANDLE id{};
    Properties config;
    Properties result;
    ULONG stop_status{ERROR_SUCCESS};
    bool active{};

    void stop() noexcept {
        if (!active) return;
        stop_status = ControlTraceW(id, nullptr, &result.props, EVENT_TRACE_CONTROL_STOP);
        if (stop_status == ERROR_SUCCESS || stop_status == ERROR_WMI_INSTANCE_NOT_FOUND)
            active = false;
    }

    ~Session() { stop(); }
};

struct Consumer {
    TRACEHANDLE id{invalid_trace};
    ~Consumer() { if (id != invalid_trace) CloseTrace(id); }
};

struct Receiver {
    struct Queued {
        std::uint64_t order;
        Event event;
    };
    struct Later {
        bool operator()(const Queued& a, const Queued& b) const noexcept {
            return a.event.seconds == b.event.seconds ? a.order > b.order : a.event.seconds > b.event.seconds;
        }
    };

    const std::function<void(const Event&)>& sink;
    TraceStats& stats;
    std::stop_token token;
    bool live;
    TRACEHANDLE session{};
    bool ambiguous_legacy_cpu{};
    std::uint32_t logical_processors{};
    std::uint32_t queried_interval{};
    bool have_interval{};
    bool first{true};
    bool failed{};
    ULONGLONG next_query{};
    std::int64_t latest{std::numeric_limits<std::int64_t>::min()};
    double reorder_window{}, latest_input{-std::numeric_limits<double>::infinity()};
    double latest_output{-std::numeric_limits<double>::infinity()};
    std::uint64_t sequence{};
    std::priority_queue<Queued, std::vector<Queued>, Later> pending;

    void deliver(const Event& event) {
        if (event.seconds < latest_output) ++stats.late_delivered;
        latest_output = (std::max)(latest_output, event.seconds);
        sink(event);
        ++stats.events;
    }

    void pop() {
        deliver(pending.top().event);
        pending.pop();
    }

    void push(Event event) {
        if (reorder_window == 0) {
            deliver(event);
            return;
        }
        latest_input = (std::max)(latest_input, event.seconds);
        pending.push(Queued{sequence++, std::move(event)});
        const auto watermark = latest_input - reorder_window;
        while (!pending.empty() && pending.top().event.seconds <= watermark) pop();
        if (pending.size() > 8192) {
            ++stats.reorder_forced;
            pop();
        }
    }
};

double elapsed(std::int64_t from, std::int64_t to, std::int64_t frequency) {
    // Subtract in integer space without signed overflow or losing adjacent ticks.
    if (to < from) return -elapsed(to, from, frequency);
    const auto ticks = static_cast<std::uint64_t>(to) - static_cast<std::uint64_t>(from);
    return static_cast<double>(ticks) / static_cast<double>(frequency);
}

void WINAPI receive(PEVENT_RECORD record) noexcept {
    auto& receiver = *static_cast<Receiver*>(record->UserContext);
    if (receiver.failed || record->EventHeader.ProviderId == trace_header_guid) return;
    auto& stats = receiver.stats;
    try {
        Event event;
        if (!decode(*record, event)) {
            ++stats.malformed;
            return;
        }
        if (receiver.ambiguous_legacy_cpu && event.kind != Kind::driver &&
            !(record->EventHeader.Flags & EVENT_HEADER_FLAG_PROCESSOR_INDEX)) event.cpu = unknown_id;
        if (receiver.first) {
            stats.origin = event.raw;
            receiver.first = false;
        }
        if (event.raw < receiver.latest) ++stats.out_of_order;
        receiver.latest = (std::max)(receiver.latest, event.raw);
        event.seconds = elapsed(stats.origin, event.raw, stats.clock_frequency);
        if (event.kind == Kind::profile_interval) {
            event.peer = receiver.logical_processors ? receiver.logical_processors : unknown_id;
            receiver.have_interval = true;
        }
        if (event.kind == Kind::sample && receiver.queried_interval && !receiver.have_interval) {
            Event config;
            config.kind = Kind::profile_interval;
            config.provider = performance_provider;
            config.opcode = 73;
            config.version = 2;
            config.has_value = true;
            config.value = receiver.queried_interval;
            config.peer = receiver.logical_processors ? receiver.logical_processors : unknown_id;
            config.raw = event.raw;
            config.seconds = event.seconds;
            config.name = "Time-source interval queried at trace startup";
            receiver.have_interval = true;
            receiver.push(std::move(config));
        }
        if ((event.kind == Kind::dpc || event.kind == Kind::isr || event.kind == Kind::driver) &&
            stats.clock_type == 1 &&
            event.related_raw > 0 && event.related_raw <= event.raw) {
            event.has_duration = true;
            event.duration_seconds = elapsed(event.related_raw, event.raw, stats.clock_frequency);
            if (event.kind == Kind::driver)
                event.seconds = elapsed(stats.origin, event.related_raw, stats.clock_frequency);
        }
        receiver.push(std::move(event));
    } catch (...) {
        receiver.failed = true;
    }
}

ULONG WINAPI buffer(PEVENT_TRACE_LOGFILEW file) noexcept {
    auto& receiver = *static_cast<Receiver*>(file->Context);
    auto& stats = receiver.stats;
    stats.events_lost = (std::max)(stats.events_lost, std::uint64_t{file->EventsLost});
    const auto now = GetTickCount64();
    if (receiver.live && now >= receiver.next_query && !receiver.token.stop_requested()) {
        receiver.next_query = now + 1000;
        Properties query;
        if (ControlTraceW(receiver.session, nullptr, &query.props, EVENT_TRACE_CONTROL_QUERY) == ERROR_SUCCESS) {
            stats.events_lost = (std::max)(stats.events_lost, std::uint64_t{query.props.EventsLost});
            stats.buffers_lost = std::uint64_t{query.props.LogBuffersLost} + query.props.RealTimeBuffersLost;
            stats.loss_known = true;
        }
    }
    return !receiver.failed && (receiver.live || !receiver.token.stop_requested());
}

ULONG flags(const TraceOptions& options) {
    const auto mode = options.mode;
    ULONG result = EVENT_TRACE_FLAG_PROCESS | EVENT_TRACE_FLAG_THREAD | EVENT_TRACE_FLAG_IMAGE_LOAD;
    if (mode == TraceOptions::Mode::custom) {
        const auto& c = options.custom;
        if (c.cpu) result |= EVENT_TRACE_FLAG_PROFILE;
        if (c.scheduler) result |= EVENT_TRACE_FLAG_CSWITCH | EVENT_TRACE_FLAG_DISPATCHER;
        if (c.disk) result |= EVENT_TRACE_FLAG_DISK_IO | EVENT_TRACE_FLAG_DISK_IO_INIT | EVENT_TRACE_FLAG_DISK_FILE_IO;
        if (c.files) result |= EVENT_TRACE_FLAG_FILE_IO | EVENT_TRACE_FLAG_FILE_IO_INIT;
        if (c.network) result |= EVENT_TRACE_FLAG_NETWORK_TCPIP;
        if (c.interrupts) result |= EVENT_TRACE_FLAG_DPC | EVENT_TRACE_FLAG_INTERRUPT;
        if (c.registry) result |= EVENT_TRACE_FLAG_REGISTRY;
        if (c.virtual_memory) result |= EVENT_TRACE_FLAG_MEMORY_PAGE_FAULTS | EVENT_TRACE_FLAG_MEMORY_HARD_FAULTS |
            EVENT_TRACE_FLAG_VIRTUAL_ALLOC;
        if (options.driver_io) result |= EVENT_TRACE_FLAG_DRIVER;
        return result;
    }
    if (mode != TraceOptions::Mode::lightweight) {
        result |= EVENT_TRACE_FLAG_CSWITCH | EVENT_TRACE_FLAG_DISPATCHER | EVENT_TRACE_FLAG_PROFILE |
            EVENT_TRACE_FLAG_DISK_IO | EVENT_TRACE_FLAG_DISK_FILE_IO | EVENT_TRACE_FLAG_FILE_IO |
            EVENT_TRACE_FLAG_FILE_IO_INIT | EVENT_TRACE_FLAG_NETWORK_TCPIP;
    }
    if (options.interrupt_timing || mode != TraceOptions::Mode::lightweight)
        result |= EVENT_TRACE_FLAG_DPC | EVENT_TRACE_FLAG_INTERRUPT;
    if (options.driver_io) result |= EVENT_TRACE_FLAG_DRIVER;
    if (mode == TraceOptions::Mode::deep) {
        result |= EVENT_TRACE_FLAG_REGISTRY |
            EVENT_TRACE_FLAG_MEMORY_PAGE_FAULTS | EVENT_TRACE_FLAG_MEMORY_HARD_FAULTS |
            EVENT_TRACE_FLAG_VIRTUAL_ALLOC;
    }
    return result;
}

ULONG start(Session& session, const TraceOptions& options) {
    auto& props = session.config.props;
    auto name = options.logger_name;
    props.Wnode.Guid = options.logger_guid;
    if (name.empty()) {
        if (FAILED(CoCreateGuid(&props.Wnode.Guid))) return ERROR_GEN_FAILURE;
        wchar_t guid[40]{};
        if (!StringFromGUID2(props.Wnode.Guid, guid, static_cast<int>(std::size(guid)))) return ERROR_GEN_FAILURE;
        name = std::wstring(L"TITAN-KernelObservatory-") + guid;
    }
    if (name.size() >= std::size(session.config.logger) || props.Wnode.Guid == GUID{})
        return ERROR_INVALID_PARAMETER;
    std::copy(name.begin(), name.end(), session.config.logger);
    props.Wnode.Flags = WNODE_FLAG_TRACED_GUID;
    props.Wnode.ClientContext = 1;
    props.BufferSize = options.buffer_kb;
    props.MinimumBuffers = options.min_buffers;
    props.MaximumBuffers = options.max_buffers;
    props.FlushTimer = 1;
    props.LogFileMode = EVENT_TRACE_REAL_TIME_MODE;
    if (options.system) {
        props.LogFileMode |= system_logger_mode;
        props.EnableFlags = flags(options);
    }
    if (options.recording.empty()) {
        props.LogFileNameOffset = 0;
    } else {
        const auto full = GetFullPathNameW(options.recording.c_str(),
            static_cast<DWORD>(std::size(session.config.path)), session.config.path, nullptr);
        if (!full || full >= std::size(session.config.path)) return ERROR_BAD_PATHNAME;
        const auto attributes = GetFileAttributesW(session.config.path);
        if (attributes != INVALID_FILE_ATTRIBUTES) return ERROR_FILE_EXISTS;
        const auto error = GetLastError();
        if (error != ERROR_FILE_NOT_FOUND) return error;
        props.LogFileMode |= options.circular ? EVENT_TRACE_FILE_MODE_CIRCULAR : EVENT_TRACE_FILE_MODE_SEQUENTIAL;
        props.MaximumFileSize = options.max_recording_mb;
    }
    const auto status = StartTraceW(&session.id, session.config.logger, &props);
    session.active = status == ERROR_SUCCESS;
    return status;
}
}

DWORD run_trace(const TraceOptions& options, const std::function<void(const Event&)>& sink,
                std::stop_token token, TraceStats& stats) {
    stats = {};
    if (token.stop_requested()) return ERROR_CANCELLED;
    if (options.reorder_ms > 10'000 || (!options.input.empty() && !options.recording.empty()) ||
        (!options.recording.empty() && !options.max_recording_mb) ||
        options.buffer_kb < 16 || options.buffer_kb > 256 || !options.min_buffers ||
        options.max_buffers < options.min_buffers || options.max_buffers > 1024 ||
        (options.stack_sampling && (!options.system || options.mode == TraceOptions::Mode::lightweight ||
            (options.mode == TraceOptions::Mode::custom && !options.custom.cpu))) ||
        ((options.pool_tracing || options.driver_io) && !options.system))
        return ERROR_INVALID_PARAMETER;

    ProfilePrivilege privilege;
    if (options.input.empty() && options.system &&
        (options.mode != TraceOptions::Mode::lightweight || options.pool_tracing || options.driver_io)) {
        const auto status = privilege.acquire();
        if (status != ERROR_SUCCESS) return status;
    }
    Session session;
    auto input = options.input;
    EVENT_TRACE_LOGFILEW file{};
    const bool live = input.empty();
    if (live) {
        const auto status = start(session, options);
        if (status != ERROR_SUCCESS) return status;
        file.LoggerName = session.config.logger;
        file.ProcessTraceMode = PROCESS_TRACE_MODE_REAL_TIME;
    } else {
        file.LogFileName = input.data();
    }

    Receiver receiver{sink, stats, token, live, session.id};
    receiver.reorder_window = options.reorder_ms / 1000.0;
    file.Context = &receiver;
    file.ProcessTraceMode |= PROCESS_TRACE_MODE_EVENT_RECORD | PROCESS_TRACE_MODE_RAW_TIMESTAMP;
    file.EventRecordCallback = receive;
    file.BufferCallback = buffer;
    Consumer consumer{OpenTraceW(&file)};
    if (consumer.id == invalid_trace) return GetLastError();
    receiver.ambiguous_legacy_cpu = live ? GetActiveProcessorGroupCount() > 1
                                        : file.LogfileHeader.NumberOfProcessors > 64;
    receiver.logical_processors = live ? GetActiveProcessorCount(ALL_PROCESSOR_GROUPS)
                                       : file.LogfileHeader.NumberOfProcessors;
    stats.logical_processors = receiver.logical_processors;
    stats.os_major = file.LogfileHeader.VersionDetail.MajorVersion;
    stats.os_minor = file.LogfileHeader.VersionDetail.MinorVersion;
    stats.os_build = file.LogfileHeader.ProviderVersion;
    stats.boot_filetime = file.LogfileHeader.BootTime.QuadPart;
    stats.start_filetime = file.LogfileHeader.StartTime.QuadPart;

    stats.clock_type = live ? 1 : file.LogfileHeader.ReservedFlags;
    if (stats.clock_type == 1) {
        stats.clock_frequency = file.LogfileHeader.PerfFreq.QuadPart;
        if (live && stats.clock_frequency <= 0) {
            LARGE_INTEGER frequency{};
            if (QueryPerformanceFrequency(&frequency)) stats.clock_frequency = frequency.QuadPart;
        }
    } else if (stats.clock_type == 2) {
        stats.clock_frequency = 10'000'000;
    }
    if (stats.clock_frequency <= 0) return ERROR_NOT_SUPPORTED;

    if (live) {
        if (options.pool_tracing) {
            constexpr GUID system_memory{0x82958ca9,0xb6cd,0x47f8,{0xa3,0xa8,0x03,0xae,0x85,0xa4,0xbc,0x24}};
            constexpr ULONGLONG system_memory_kw_pool = 8;
            const auto status = EnableTraceEx2(session.id, &system_memory, EVENT_CONTROL_CODE_ENABLE_PROVIDER,
                TRACE_LEVEL_VERBOSE, system_memory_kw_pool, 0, 0, nullptr);
            if (status != ERROR_SUCCESS) return status;
        }
        if (options.stack_sampling || options.pool_tracing) {
            CLASSIC_EVENT_ID ids[3]{};
            unsigned count{};
            if (options.stack_sampling) {
                ids[count].EventGuid = performance_provider;
                ids[count++].Type = 46;
            }
            if (options.pool_tracing) {
                ids[count].EventGuid = pool_provider;
                ids[count++].Type = 32;
                ids[count].EventGuid = pool_provider;
                ids[count++].Type = 33;
            }
            const auto status = TraceSetInformation(session.id, TraceStackTracingInfo, ids, count * sizeof(ids[0]));
            if (status != ERROR_SUCCESS) return status;
        }
        for (const auto& provider : options.providers) {
            const auto status = EnableTraceEx2(session.id, &provider, EVENT_CONTROL_CODE_ENABLE_PROVIDER,
                TRACE_LEVEL_VERBOSE, 0, 0, 0, nullptr);
            if (status != ERROR_SUCCESS) return status;
        }
        if (options.system && (flags(options) & EVENT_TRACE_FLAG_PROFILE)) {
            receiver.queried_interval = query_time_profile_interval();
        }
    } else {
        stats.events_lost = file.LogfileHeader.EventsLost;
        stats.buffers_lost = file.LogfileHeader.BuffersLost;
        stats.loss_known = file.LogfileHeader.EndTime.QuadPart != 0;
        stats.partial_recording = !stats.loss_known;
    }

    ULONG status{};
    {
        const std::stop_callback stop(token, [&session, live] { if (live) session.stop(); });
        status = ProcessTrace(&consumer.id, 1, nullptr, nullptr);
    }
    if (!receiver.failed) {
        try {
            while (!receiver.pending.empty()) receiver.pop();
        } catch (...) {
            receiver.failed = true;
        }
    }
    if (live) {
        session.stop();
        if (session.stop_status == ERROR_SUCCESS) {
            const auto& props = session.result.props;
            stats.events_lost = (std::max)(stats.events_lost, std::uint64_t{props.EventsLost});
            stats.buffers_lost = std::uint64_t{props.LogBuffersLost} + props.RealTimeBuffersLost;
            stats.loss_known = true;
        }
    }
    if (receiver.failed) return ERROR_UNHANDLED_EXCEPTION;
    if (token.stop_requested() && (status == ERROR_CANCELLED || status == ERROR_WMI_INSTANCE_NOT_FOUND))
        return ERROR_SUCCESS;
    return status;
}
}

