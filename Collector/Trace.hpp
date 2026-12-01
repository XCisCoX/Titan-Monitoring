#pragma once
#include <windows.h>
#include <cstdint>
#include <functional>
#include <stop_token>
#include <string>
#include <vector>

namespace titan {
constexpr std::uint32_t unknown_id = UINT32_MAX;

enum class Kind {
    unknown, process_start, process_end, thread_start, thread_end, image_load, image_unload,
    context_switch, thread_ready, sample, disk_read, disk_write, file, registry, network,
    page_fault, virtual_memory, dpc, isr, custom, stack, loss, driver
};

struct Event {
    Kind kind{};
    std::int64_t raw{};
    double seconds{};
    std::uint32_t pid{unknown_id}, tid{unknown_id}, cpu{unknown_id}, peer{unknown_id};
    std::uint64_t value{}, address{};
    std::int64_t related_raw{};
    std::uint64_t source_sequence{};
    std::uint32_t source_flags{};
    std::uint32_t image_stamp{};
    std::int32_t source_status{};
    std::uint32_t attributed_module_size{}, attributed_module_rva{}, attributed_module_stamp{};
    std::uint16_t cpu_group{}, cpu_number{};
    std::uint8_t opcode{}, version{}, wait_reason{}, thread_state{};
    std::uint16_t id{};
    bool rundown{}, has_value{}, has_duration{}, address_opaque{};
    double duration_seconds{};
    GUID provider{}, activity{};
    std::string name, attributed_module;
    std::vector<std::uint64_t> frames;
};

struct TraceOptions {
    std::wstring input, recording;
    enum class Mode { lightweight, balanced, deep };
    Mode mode = Mode::lightweight;
    bool system = true;
    bool service_feed = false;
    bool stack_sampling = false;
    bool interrupt_timing = false;
    bool circular = false;
    unsigned max_recording_mb = 256;
    unsigned reorder_ms{};
    std::vector<GUID> providers;
    std::wstring logger_name;
    GUID logger_guid{};
};

struct TraceStats {
    std::uint64_t events{}, malformed{}, events_lost{}, buffers_lost{}, out_of_order{};
    std::int64_t clock_frequency{}, origin{};
    unsigned clock_type{};
    bool loss_known{}, partial_recording{};
    std::uint64_t retention_evicted{};
    std::uint64_t reorder_forced{}, late_delivered{};
    std::uint64_t live_delivery_lost{};
};

const char* kind_name(Kind) noexcept;
const char* record_quality(const Event&) noexcept;
DWORD run_trace(const TraceOptions&, const std::function<void(const Event&)>&,
                std::stop_token, TraceStats&);
}

